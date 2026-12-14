/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Terminals.
 *
 * One line discipline serves the virtual consoles and the pseudo
 * terminal slaves: canonical editing with echo, signal characters,
 * software flow control, and job-control checks against the
 * controlling terminal.  The consoles render through the HAL console
 * with a small ANSI escape subset and keep per-terminal history for
 * switching; a pseudo terminal moves bytes between its master and slave
 * through a ring buffer instead.
 */

#include "kern/tty.h"
#include <kern/kcrt.h>

#include "kern/clock.h"
#include "kern/cred.h"
#include "kern/file.h"
#include "kern/cdev.h"
#include "kern/kmem.h"
#include "kern/input-keymap.h"
#include "kern/lock.h"
#include "kern/poll.h"
#include "kern/process.h"
#include "kern/sched.h"
#include "kern/syscall.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include "kern/waitq.h"

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/limits.h>
#include <hal/hal.h>
#include "kern/text-display.h"
#include "tty-csi.h"
#include "tty-input.h"
#include "tty-output.h"
#include <uapi/poll.h>
#include <uapi/termios.h>

/*
 * The bytes of a terminal's input queue, {MAX_INPUT}.  Canonical and
 * non-canonical input share the queue, so the limit is on bytes alone and
 * not on how many lines they make.  It is a multiple of eight so that the
 * marks of the queue fill whole bytes.
 */
#define TTY_INPUT_MAX ((unsigned)MAX_INPUT)
#define TTY_INPUT_MARK_BYTES (TTY_INPUT_MAX / 8U)

/*
 * The fill of the input queue at which IXOFF asks the sender to stop
 * (three quarters), and the fill at which it asks the sender to go on
 * (one quarter).  POSIX leaves the point to the implementation; the gap
 * between the two keeps a reader that is only a little slower from
 * sending a stop and a start for every few bytes.
 */
#define TTY_IXOFF_HIGH (TTY_INPUT_MAX / 4U * 3U)
#define TTY_IXOFF_LOW (TTY_INPUT_MAX / 4U)

/*
 * The longest canonical line, {MAX_CANON}, its terminator included.  The
 * line being edited takes text only while it is shorter than this by one
 * byte, so the newline, VEOL or VEOF that ends it always fits in the line.
 */
#define TTY_CANON_MAX ((unsigned)MAX_CANON)
#define TTY_VT_COUNT 4U
/*
 * The bytes each virtual terminal keeps of what it showed.  A kernel for a
 * machine of a few MiB keeps a quarter.
 */
#if CONFIG_KERN_SMALL_MEMORY
#define TTY_VT_HISTORY 2048U
#else
#define TTY_VT_HISTORY 8192U
#endif
/*
 * The echo one input byte can produce.  An ordinary byte echoes at most two
 * characters; erasing a word or reprinting the line echoes up to six for each
 * byte of the line, so this covers a line of 256 bytes, and the echo of a
 * longer one is cut short (the line itself is kept whole).
 */
#define TTY_ECHO_MAX (256U * 6U + 4U)
#define TTY_VDISABLE ((cc_t)0xffU)

/*
 * UNIX98-style pseudo terminals.  The slave uses the same termios and
 * background-process checks as the physical console; only its byte
 * transport is different.
 */
#define PTY_MAX TTY_PTY_MAX
#define PTY_OUTPUT_MAX 4096U

struct tty {
	struct spinlock lock;
	struct wait_queue read_waitq;
	struct wait_queue write_waitq;
	struct termios termios;
	struct winsize winsize;
	pid_t session;
	pid_t foreground_pgrp;
	uint64_t association_generation;

	/*
	 * The input queue, a ring of input_used bytes from input_tail.
	 *
	 * In canonical mode its first line_used bytes are completed lines
	 * and the rest is the line being edited.  The last byte of each
	 * completed line is marked in input_ends_line; a line ended by VEOF
	 * keeps that VEOF byte as its last byte and is marked in
	 * input_ends_file as well, so a canonical read returns the bytes
	 * before it and drops it, while a non-canonical reader, after the
	 * mode changes, receives it as the BSD line discipline delivers it.
	 * Outside canonical mode line_used is zero and the marks mean
	 * nothing; entering canonical mode marks the queue afresh.  Since
	 * both modes read the same bytes, changing mode moves nothing and
	 * loses nothing.  A byte keeps its marks only while it is in a
	 * completed line: a byte added to the queue is unmarked.
	 */
	uint8_t input[TTY_INPUT_MAX];
	uint8_t input_ends_line[TTY_INPUT_MARK_BYTES];
	uint8_t input_ends_file[TTY_INPUT_MARK_BYTES];
	unsigned input_head;
	unsigned input_tail;
	unsigned input_used;
	unsigned line_used;
	unsigned hungup;
	unsigned output_stopped;
	unsigned output_stopped_by_ixon;
	unsigned literal_next;

	/* The column the terminal's cursor is in, kept by the output processing. */
	unsigned output_column;

	/* Whether IXOFF has sent VSTOP and not yet VSTART, so the sender is stopped. */
	unsigned input_stopped_sent;
};

enum tty_background_operation {
	TTY_BACKGROUND_READ,
	TTY_BACKGROUND_WRITE,
	TTY_BACKGROUND_CONTROL,
};

/*
 * What one byte typed in canonical mode does to the line being edited.
 *
 * Only an unquoted byte can be anything but text; VLNEXT makes the next
 * byte text whatever it is.
 */
enum tty_edit_action {
	TTY_EDIT_TEXT,
	TTY_EDIT_ERASE,
	TTY_EDIT_KILL,
	TTY_EDIT_WORD_ERASE,
	TTY_EDIT_REPRINT,
	TTY_EDIT_END_LINE,
	TTY_EDIT_END_FILE,
};

struct tty_input_result {
	uint8_t echo[TTY_ECHO_MAX];
	size_t echo_length;
	pid_t signal_session;
	pid_t signal_pgrp;
	int signal_number;
	unsigned output_flags;
	unsigned notify;
	unsigned flow_changed;
	unsigned output_stopped;

	/* The flow-control character IXOFF asks the caller to send, when control_pending is set. */
	uint8_t control_byte;
	unsigned control_pending;
};

/*
 * The VMIN and VTIME timer of one read, kept across its sleeps.
 *
 * A read looks at ICANON afresh each time it wakes.  The first pass that
 * finds non-canonical mode takes the VMIN and VTIME in force into the
 * timer, and the read finishes by them however they change later, as long
 * as it stays in non-canonical mode.  A pass in canonical mode disarms the
 * timer, so a read that comes back to non-canonical mode takes the
 * settings then in force.  The timer lives on the stack of the read and
 * dies with it.
 */
struct tty_read_timer {
	/* Whether minimum and deciseconds below hold the settings of the read. */
	unsigned armed;

	/*
	 * Whether the next timer may take over the deadline a stop of this
	 * same system call left behind.  Only the first timer of a call may:
	 * a timer started later belongs to settings the stopped call never saw.
	 */
	unsigned deadline_reusable;

	/* The VMIN, clamped to the read's size, that the timer is armed for. */
	unsigned minimum;

	/* The VTIME, in tenths of a second, that the timer is armed for. */
	unsigned deciseconds;

	/* How many bytes were queued when the inter-byte timer last restarted. */
	unsigned timed_input_used;

	/* Whether the deadline passed, which ends the read with what is queued. */
	unsigned expired;

	/* When the timer runs out, or zero when the read waits without one. */
	uint64_t deadline;
};

struct pty_pair {
	struct spinlock lock;
	struct wait_queue output_waitq;
	struct tty slave;
	uint8_t output[PTY_OUTPUT_MAX];
	unsigned output_head;
	unsigned output_tail;
	unsigned output_used;
	unsigned slave_output_stopped;
	unsigned index;
	unsigned generation;
	unsigned active;
	unsigned locked;
	unsigned master_open;
	unsigned slave_opens;
	unsigned slave_ever_opened;

	/*
	 * Who the terminal belongs to while it is in use.  A login server
	 * hands the terminal to the person who just authenticated and closes
	 * it to everybody else, so this has to be settable and has to
	 * survive: the node in /dev is made afresh on every lookup, so the
	 * ownership cannot live there.
	 */
	uid_t owner_uid;
	gid_t owner_gid;
	mode_t owner_mode;
};

struct pty_handle {
	struct pty_pair *pair;
	unsigned generation;
	unsigned master;
};

static struct tty console_ttys[TTY_VT_COUNT];

/*
 * How many graphical owners (GPU display leases) hold the keyboard away from
 * the console (ws035-p097); the keyboard reaches the console at zero.
 * Changed and read atomically.
 */
static unsigned console_input_holds;
static struct spinlock console_output_lock;
static unsigned active_vt;

/*
 * The escape-sequence reader of each virtual console.
 *
 * A sequence may arrive split across writes, so its parameters wait here.
 * console_output_lock serializes every use; a console that redraws from
 * its history resets its reader first.
 */
static struct tty_csi_parser console_escape[TTY_VT_COUNT];

/*
 * The graphic rendition each virtual console writes text with.
 *
 * It starts as plain text (the zero value is not plain, so a console
 * starts it in tty_console_init) and changes only through a
 * select-graphic-rendition command.  console_output_lock protects it.
 */
static struct tty_csi_attribute console_attribute[TTY_VT_COUNT];

/*
 * Whether a cell on the screen of each virtual console may carry an
 * attribute other than plain text.
 *
 * A board's character output may keep a cell's old attribute when it
 * writes a new character there, so after any rendition was used, text is
 * written with its attribute set explicitly, plain text included.  The
 * mark is set when non-plain text is written and cleared when the whole
 * screen is blanked.  console_output_lock protects it.
 */
static unsigned console_attribute_marked[TTY_VT_COUNT];

static char vt_history[TTY_VT_COUNT][TTY_VT_HISTORY];
static size_t vt_history_used[TTY_VT_COUNT];
static struct spinlock pty_registry_lock;
static struct pty_pair pty_pairs[PTY_MAX];

static void tty_flush_input_locked(struct tty *tty);
static void tty_default_termios(struct termios *termios);
static unsigned tty_console_rows(void);
static unsigned tty_console_columns(void);
static void tty_console_csi(unsigned vt);
static void tty_console_text(unsigned vt, const char *bytes, unsigned length);
static void tty_console_attributed_byte(char byte, uint8_t attribute);
static int tty_render_is_text(unsigned char byte);
static void tty_render(unsigned vt, const char *bytes, size_t length);
static void tty_echo(struct tty *tty, const char *bytes, size_t length);
static unsigned tty_input_index(const struct tty *tty, unsigned offset);
static unsigned tty_input_mark(const uint8_t *marks, unsigned index);
static void tty_input_set_mark(uint8_t *marks, unsigned index, unsigned marked);
static void tty_input_append_locked(struct tty *tty, uint8_t byte);
static uint8_t tty_input_take_locked(struct tty *tty);
static uint8_t tty_edit_last(const struct tty *tty);
static uint8_t tty_edit_remove_last_locked(struct tty *tty);
static void tty_end_line_locked(struct tty *tty, unsigned ends_file);
static int tty_cc_matches(const struct tty *tty, unsigned index, uint8_t byte);
static void tty_echo_append(struct tty_input_result *result, uint8_t byte);
static void tty_echo_character(const struct tty *tty, struct tty_input_result *result, uint8_t byte);
static void tty_echo_erase(const struct tty *tty, struct tty_input_result *result, uint8_t byte);
static void tty_echo_queue_full(const struct tty *tty, struct tty_input_result *result);
static enum tty_edit_action tty_canonical_action(const struct tty *tty, uint8_t byte);
static void tty_erase_word_locked(struct tty *tty, struct tty_input_result *result);
static void tty_canonical_byte_locked(struct tty *tty, uint8_t byte, int quoted, struct tty_input_result *result);
static void tty_input_byte_locked(struct tty *tty, uint8_t byte, struct tty_input_result *result);
static void tty_switch_mode_locked(struct tty *tty, unsigned old_lflag);
static int tty_process_controls(struct tty *tty, struct process *process);
static void tty_advance_association_locked(struct tty *tty);
static int tty_assign_controlling(struct tty *tty, struct process *process);
static int tty_background(struct tty *tty, struct process *process, enum tty_background_operation operation);
static int tty_wait_output_enabled(struct tty *tty, struct file *file);
static size_t tty_read_line_locked(struct tty *tty, uint8_t *output, size_t size);
static size_t tty_read_queued_locked(struct tty *tty, uint8_t *output, size_t size);
static int tty_read_timer_start_locked(struct tty *tty, struct tty_read_timer *timer, unsigned minimum, unsigned deciseconds);
static int tty_read_raw_ready_locked(struct tty *tty, struct tty_read_timer *timer, size_t size, int nonblocking, int *ready);
static ssize_t tty_read(struct tty *tty, void *buffer, size_t size, int nonblocking);
static int tty_speed_named(speed_t speed);
static int tty_termios_valid(const struct termios *value);
static int tty_ioctl_instance(struct tty *tty, struct file *file, unsigned long request, uintptr_t argument);
static ssize_t tty_instance_read(struct tty *tty, struct file *file, void *buffer, size_t size);
static ssize_t tty_instance_write(struct tty *tty, struct file *file, const void *buffer, size_t size);
static int tty_instance_poll(struct tty *tty, struct file *file, short events, short *revents);
static ssize_t tty_backend_write(struct tty *tty, struct file *file, const void *buffer, size_t size);
static ssize_t tty_output_send(struct tty *tty, struct file *file, const uint8_t *bytes, size_t size, int echo);
static int tty_output_nonblocking(struct file *file);
static int tty_output_sleep(struct tty *tty, unsigned milliseconds);
static void tty_output_snapshot(struct tty *tty, unsigned *oflag, unsigned *column);
static void tty_output_set_column(struct tty *tty, unsigned oflag, unsigned column);
static ssize_t tty_output_console(struct tty *tty, struct file *file, const uint8_t *bytes, size_t size, int echo);
static ssize_t tty_output_pty(struct tty *tty, struct pty_pair *pair, struct file *file, const uint8_t *bytes, size_t size, int echo);
static int tty_send_control_now(struct tty *tty, uint8_t byte);
static void tty_input_unthrottle(struct tty *tty);
static void tty_input_deliver_stop(struct tty *tty, const struct tty_input_result *result);
static void tty_ixoff_check_locked(struct tty *tty, struct tty_input_result *result);
static struct tty *tty_controlling(void);
static int pty_handle_valid_locked(const struct pty_handle *handle);
static ssize_t pty_output_bytes(struct pty_pair *pair, const uint8_t *bytes, size_t length, int nonblocking);
static struct pty_pair * tty_backend_pair(struct tty *tty);
static void tty_backend_set_flow(struct tty *tty, unsigned stopped);
static int tty_backend_drain(struct tty *tty, struct file *file);
static int tty_backend_flush_output(struct tty *tty, struct file *file);
static int tty_backend_send_control(struct tty *tty, struct file *file, uint8_t byte);
static void pty_input_byte(struct pty_pair *pair, uint8_t byte);
static int pty_master_open(struct file *file);
static int pty_master_close(struct file *file);
static ssize_t pty_master_read(struct file *file, void *buffer, size_t size);
static ssize_t pty_master_write(struct file *file, const void *buffer, size_t size);
static int pty_master_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int pty_master_poll(struct file *file, short events, short *revents);
static int pty_slave_open(struct file *file);
static int pty_slave_close(struct file *file);
static ssize_t pty_slave_read(struct file *file, void *buffer, size_t size);
static ssize_t pty_slave_write(struct file *file, const void *buffer, size_t size);
static int pty_slave_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int pty_slave_poll(struct file *file, short events, short *revents);

static const struct file_ops pty_master_file_ops = {
	.read = pty_master_read,
	.write = pty_master_write,
	.ioctl = pty_master_ioctl,
	.poll = pty_master_poll,
	.close = pty_master_close,
};

static const struct cdev_ops pty_ptmx_ops = {
	.open = pty_master_open,
};

const struct file_ops tty_pty_slave_file_ops = {
	.open = pty_slave_open,
	.read = pty_slave_read,
	.write = pty_slave_write,
	.ioctl = pty_slave_ioctl,
	.poll = pty_slave_poll,
	.close = pty_slave_close,
};

/*
 * Initializes the virtual consoles with default settings.
 */
int
tty_console_init(
	void)
{
	unsigned i;

	/* Starts every console empty with the first one active. */
	kern_memset(console_ttys, 0, sizeof(console_ttys));
	kern_memset(vt_history_used, 0, sizeof(vt_history_used));
	active_vt = 0;
	spin_init(&console_output_lock, LOCK_RANK_TTY, "console output");
	for (i = 0; i < TTY_VT_COUNT; i++) {
		spin_init(&console_ttys[i].lock, LOCK_RANK_TTY, "virtual tty");
		waitq_init(&console_ttys[i].read_waitq, "virtual tty input");
		waitq_init(&console_ttys[i].write_waitq, "virtual tty output");
		tty_default_termios(&console_ttys[i].termios);
		console_ttys[i].winsize.ws_row = tty_console_rows();
		console_ttys[i].winsize.ws_col = tty_console_columns();
		console_ttys[i].association_generation = 1;
	}

	/* Starts every console reading text and writing plain text. */
	for (i = 0; i < TTY_VT_COUNT; i++) {
		tty_csi_reset(&console_escape[i]);
		tty_csi_attribute_reset(&console_attribute[i]);
		console_attribute_marked[i] = 0;
	}

	/* Reports the initialized consoles. */
	return 0;
}

/*
 * Reports the number of virtual consoles.
 */
unsigned
tty_vt_count(
	void)
{
	return TTY_VT_COUNT;
}

/*
 * Reports the active virtual console.
 */
unsigned
tty_vt_active(
	void)
{
	return active_vt;
}

/*
 * Switches the display to a virtual console, replaying its history.
 */
int
tty_vt_activate(
	unsigned vt)
{
	unsigned long irq;

	/* Rejects an unknown console. */
	if (vt >= TTY_VT_COUNT)
		return EINVAL;

	/* Clears the screen and re-renders the console's history. */
	irq = spin_lock_irqsave(&console_output_lock);

	active_vt = vt;
	kern_text_clear();

	/*
	 * The history may begin inside a sequence or after a rendition was
	 * chosen, so the replay starts from text in plain rendition on the
	 * blank screen.
	 */
	tty_csi_reset(&console_escape[vt]);
	tty_csi_attribute_reset(&console_attribute[vt]);
	console_attribute_marked[vt] = 0;

	/* Draws the console's history and shows its cursor. */
	tty_render(vt, vt_history[vt], vt_history_used[vt]);
	kern_text_update_cursor();

	spin_unlock_irqrestore(&console_output_lock, irq);

	/* Reports the switched console. */
	return 0;
}

/*
 * Feeds a keyboard event to the active console.
 *
 * Alt with a function key switches consoles, navigation keys become
 * ANSI sequences for noncanonical readers, and everything else goes
 * through the line discipline.
 */
void
tty_console_input_event(
	uint32_t event)
{
	struct tty *tty;
	unsigned key;
	unsigned long irq;
	uint8_t byte;
	const char *sequence;
	size_t sequence_length;
	int accepted;
	size_t index;
	unsigned holds;

	/* While a graphical display owns the screen the keyboard is its, not the console's. */
	holds = __atomic_load_n(&console_input_holds, __ATOMIC_ACQUIRE);
	if (holds != 0U)
		return;

	key = event & INPUT_KEY_MASK;
	sequence = NULL;
	sequence_length = 0;

	/* A graph-modified function key switches the console. */
	if ((event & INPUT_KEY_GRAPH) != 0 &&
	    key >= INPUT_KEY_F1 &&
	    key <= INPUT_KEY_F4) {
		(void)tty_vt_activate(key - INPUT_KEY_F1);
		return;
	}

	tty = &console_ttys[active_vt];

	/*
	 * Expose machine-independent ANSI key sequences to noncanonical
	 * readers.  Canonical input keeps its historical behavior and ignores
	 * navigation.
	 */
	switch (key) {
	case INPUT_KEY_UP:
		sequence = "\033[A";
		sequence_length = 3;
		break;
	case INPUT_KEY_DOWN:
		sequence = "\033[B";
		sequence_length = 3;
		break;
	case INPUT_KEY_RIGHT:
		sequence = "\033[C";
		sequence_length = 3;
		break;
	case INPUT_KEY_LEFT:
		sequence = "\033[D";
		sequence_length = 3;
		break;
	case INPUT_KEY_HOME:
		sequence = "\033[H";
		sequence_length = 3;
		break;
	case INPUT_KEY_END:
		sequence = "\033[F";
		sequence_length = 3;
		break;
	case INPUT_KEY_INSERT:
		sequence = "\033[2~";
		sequence_length = 4;
		break;
	case INPUT_KEY_DELETE:
		sequence = "\033[3~";
		sequence_length = 4;
		break;
	case INPUT_KEY_PAGE_UP:
		sequence = "\033[5~";
		sequence_length = 4;
		break;
	case INPUT_KEY_PAGE_DOWN:
		sequence = "\033[6~";
		sequence_length = 4;
		break;
	default:
		break;
	}

	if (sequence != NULL) {
		accepted = 0;
		irq = spin_lock_irqsave(&tty->lock);
		if ((tty->termios.c_lflag & ICANON) == 0 &&
		    TTY_INPUT_MAX - tty->input_used >= sequence_length) {
			for (index = 0; index < sequence_length; index++)
				tty_input_append_locked(tty, (uint8_t)sequence[index]);

			/* The whole sequence is readable at once. */
			waitq_wake_all(&tty->read_waitq);
			accepted = 1;
		}

		spin_unlock_irqrestore(&tty->lock, irq);
		if (accepted)
			poll_notify();
		return;
	}

	/* Maps the key to a byte, applying the control modifier. */
	if (key == INPUT_KEY_ENTER)
		byte = '\n';
	else if (key == INPUT_KEY_BACKSPACE)
		byte = 8;
	else if (key == INPUT_KEY_TAB)
		byte = '\t';
	else if (key > 0xffU)
		return;
	else
		byte = (uint8_t)key;
	if ((event & INPUT_KEY_CTRL) != 0 && byte >= 'a' && byte <= 'z')
		byte = (uint8_t)(byte - 'a' + 1);
	else if ((event & INPUT_KEY_CTRL) != 0 && byte >= 'A' && byte <= 'Z')
		byte = (uint8_t)(byte - 'A' + 1);

	/* Runs the line discipline and delivers its echo and signal. */
	tty_console_input_byte(byte);
}

/*
 * Holds the keyboard away from the console (one more graphical owner).
 */
void
tty_console_input_hold(
	void)
{
	/* One more owner; the keyboard's events are dropped while any is there. */
	(void)__atomic_add_fetch(&console_input_holds, 1U, __ATOMIC_ACQ_REL);
}

/*
 * Lets the keyboard reach the console again when the last hold ends.
 */
void
tty_console_input_unhold(
	void)
{
	unsigned holds;

	/* One owner fewer, never below none. */
	holds = __atomic_load_n(&console_input_holds, __ATOMIC_ACQUIRE);
	while (holds != 0U) {
		if (__atomic_compare_exchange_n(&console_input_holds, &holds, holds - 1U, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
			break;
	}
}

/*
 * Feeds one character to the active console.
 */
void
tty_console_input_byte(
	uint8_t byte)
{
	struct tty *tty;
	struct tty_input_result result;
	unsigned long irq;

	tty = &console_ttys[active_vt];
	irq = spin_lock_irqsave(&tty->lock);

	tty_input_byte_locked(tty, byte, &result);

	spin_unlock_irqrestore(&tty->lock, irq);

	if (result.notify)
		poll_notify();

	/* Shows the echo under the output flags unless output is stopped. */
	if (!result.output_stopped)
		(void)tty_output_send(tty, NULL, result.echo, result.echo_length, 1);

	/* Asks the sender to stop when IXOFF found the queue filling up. */
	tty_input_deliver_stop(tty, &result);

	/* A signal character may have flushed the queue, which lets a stopped sender go on. */
	if (result.signal_number != 0)
		tty_input_unthrottle(tty);

	/* Delivers a signal character's signal. */
	if (result.signal_number != 0 &&
	    result.signal_session > 0 &&
	    result.signal_pgrp > 0)
		(void)process_signal_pgrp(result.signal_session,
		    result.signal_pgrp, result.signal_number);
}

/*
 * Reads from a terminal, subject to job control.
 */
static ssize_t
tty_instance_read(
	struct tty *tty,
	struct file *file,
	void *buffer,
	size_t size)
{
	struct process *process;
	int error;
	int nonblocking;
	ssize_t result;

	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;

	/* Rejects a missing buffer or terminal. */
	if (buffer == NULL || tty == NULL)
		return -EINVAL;
	if (size == 0)
		return 0;

	/* A background process is stopped or refused first. */
	error = tty_background(tty, process, TTY_BACKGROUND_READ);
	if (error != 0)
		return -error;

	/* Reads by the rules of the mode the terminal is in while the read lasts. */
	nonblocking = (file_status_flags_get(file) & O_NONBLOCK) != 0;
	result = tty_read(tty, buffer, size, nonblocking);

	/* Reports the read result. */
	return result;
}

/*
 * Writes to a terminal, subject to job control and flow control.
 */
static ssize_t
tty_instance_write(
	struct tty *tty,
	struct file *file,
	const void *buffer,
	size_t size)
{
	struct process *process;
	int error;

	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;

	/* Rejects a missing terminal. */
	if (tty == NULL)
		return -EINVAL;

	/* A background process is stopped or refused first. */
	error = tty_background(tty, process, TTY_BACKGROUND_WRITE);
	if (error != 0)
		return -error;
	if (buffer == NULL)
		return -EINVAL;
	error = tty_wait_output_enabled(tty, file);
	if (error != 0)
		return -error;

	/* Reports the bytes the terminal's own end accepted. */
	return tty_backend_write(tty, file, buffer, size);
}

/*
 * Sends output to whichever end of a terminal carries it.
 *
 * A virtual console renders it; a pseudo terminal queues it for whoever
 * holds the other end.  Writing to the controlling terminal has to reach
 * the right one of those, and a console's renderer ignores a pseudo
 * terminal, so the choice cannot be left to it.  Either way the output
 * flags are applied first.
 */
static ssize_t
tty_backend_write(
	struct tty *tty,
	struct file *file,
	const void *buffer,
	size_t size)
{
	ssize_t written;

	/* Sends the bytes through the output processing. */
	written = tty_output_send(tty, file, buffer, size, 0);

	/* Reports the bytes written. */
	return written;
}

/*
 * Sends bytes to a terminal's end under its output flags.
 *
 * A write waits out the delay a byte asks for (a timed delay of the output
 * flags) by sleeping, so the program that writes is the one that is held
 * back.  An echo is sent from the input path, which may run where sleeping
 * is not allowed, and a file with O_NONBLOCK must not sleep, so neither
 * waits.  The result is the bytes of the write that were taken, or a
 * negative error when none was.
 */
static ssize_t
tty_output_send(
	struct tty *tty,
	struct file *file,
	const uint8_t *bytes,
	size_t size,
	int echo)
{
	struct pty_pair *pair;
	ssize_t written;

	/* A console takes the whole run and cannot refuse it; a pseudo terminal can. */
	pair = tty_backend_pair(tty);
	if (pair == NULL) {
		written = tty_output_console(tty, file, bytes, size, echo);
	} else {
		written = tty_output_pty(tty, pair, file, bytes, size, echo);
	}

	/* Reports the bytes taken. */
	return written;
}

/* Tells whether a file refuses to sleep; no file at all (an echo) may. */
static int
tty_output_nonblocking(
	struct file *file)
{
	unsigned status;

	/* An echo has no file, and blocks as a write to a pseudo terminal's master does. */
	if (file == NULL)
		return 0;

	/* Reads the file's status flags afresh, since they may change between bytes. */
	status = (unsigned)file_status_flags_get(file);
	if ((status & O_NONBLOCK) != 0)
		return 1;

	/* The file is allowed to block. */
	return 0;
}

/*
 * Waits out the time a delay of the output flags asks for.
 *
 * The wait is cut short by a signal, which is reported as EINTR, and does
 * not happen on a hung-up terminal, whose output goes nowhere.  A thread
 * that cannot sleep (no current thread) skips the wait.
 */
static int
tty_output_sleep(
	struct tty *tty,
	unsigned milliseconds)
{
	uint64_t deadline;
	uint64_t sequence;
	uint64_t now;
	unsigned long irq;
	int error;

	/* A wait never ends early, so the deadline rounds the time up. */
	deadline = clock_ticks_ceil() + kern_ms_to_ticks(milliseconds);

	/* Sleeps until the deadline, going back to sleep after a wakeup that is not it. */
	irq = spin_lock_irqsave(&tty->lock);

	for (;;) {
		/* A hung-up terminal sends nowhere, so there is nothing to wait for. */
		if (tty->hungup)
			break;

		/* The time has passed. */
		now = clock_ticks();
		if (now >= deadline)
			break;

		/*
		 * Sleeps on the output queue.  EAGAIN means a wakeup came while
		 * the sleep had the lock dropped to look for signals, and the
		 * loop looks again.
		 */
		sequence = waitq_sequence(&tty->write_waitq);
		error = waitq_sleep(&tty->write_waitq, &tty->lock, sequence,
				    deadline, WAITQ_INTERRUPTIBLE);
		if (error == ETIMEDOUT)
			break;

		/* A signal ends the wait; the caller reports what was written so far. */
		if (error == EINTR) {
			spin_unlock_irqrestore(&tty->lock, irq);
			return EINTR;
		}

		/* A sleep that cannot be made ends the wait; the delay is not kept. */
		if (error != 0 && error != EAGAIN)
			break;
	}

	spin_unlock_irqrestore(&tty->lock, irq);

	/* Succeeded: the delay has passed or does not apply. */
	return 0;
}

/*
 * Reads the output flags and the column of a terminal.
 *
 * The two are taken together so that a byte is processed against a column
 * that belongs to the flags.
 */
static void
tty_output_snapshot(
	struct tty *tty,
	unsigned *oflag,
	unsigned *column)
{
	unsigned long irq;

	/* Reads both under the lock, so that they belong together. */
	irq = spin_lock_irqsave(&tty->lock);

	*oflag = tty->termios.c_oflag;
	*column = tty->output_column;

	spin_unlock_irqrestore(&tty->lock, irq);
}

/* Records the column the terminal's cursor is in after output. */
static void
tty_output_set_column(
	struct tty *tty,
	unsigned oflag,
	unsigned column)
{
	unsigned long irq;

	/* Without OPOST the column is not kept, so there is nothing to record. */
	if ((oflag & OPOST) == 0)
		return;

	/* Records the column under the lock that the flags are read under. */
	irq = spin_lock_irqsave(&tty->lock);

	tty->output_column = column;

	spin_unlock_irqrestore(&tty->lock, irq);
}

/*
 * Renders a run of bytes on a virtual console under its output flags.
 *
 * The processed bytes are gathered and handed to the console in runs, since
 * the console's history and screen take a run far more cheaply than one
 * byte at a time.  A delay ends the run, so the bytes before it are on the
 * screen while the writer waits.
 */
static ssize_t
tty_output_console(
	struct tty *tty,
	struct file *file,
	const uint8_t *bytes,
	size_t size,
	int echo)
{
	struct tty_output_step step;
	uint8_t pending[256];
	size_t pending_used;
	size_t done;
	unsigned oflag;
	unsigned column;
	int nonblocking;
	int error;

	/* Processes each byte, gathering what it sends. */
	pending_used = 0;
	for (done = 0;
	     done < size;
	     done++) {
		/* Reads the flags and the column the byte is processed against. */
		tty_output_snapshot(tty, &oflag, &column);
		tty_output_process(oflag, &column, bytes[done], &step);

		/* Hands the gathered run to the console when this byte's bytes would not fit. */
		if (pending_used + step.length > sizeof(pending)) {
			tty_echo(tty, (const char *)pending, pending_used);
			pending_used = 0;
		}

		/* Gathers the bytes this byte is sent as. */
		kern_memcpy(pending + pending_used, step.bytes, step.length);
		pending_used += step.length;

		/* Records the column the cursor is left in. */
		tty_output_set_column(tty, oflag, column);

		/* An echo and a file that must not sleep do not wait out a delay. */
		if (echo || step.delay_milliseconds == 0)
			continue;

		/* A file that must not sleep does not wait either; its flags may have changed. */
		nonblocking = tty_output_nonblocking(file);
		if (nonblocking)
			continue;

		/* Shows what was sent so far, then waits out the delay. */
		tty_echo(tty, (const char *)pending, pending_used);
		pending_used = 0;
		error = tty_output_sleep(tty, step.delay_milliseconds);
		if (error != 0) {
			/* Interrupted: this byte was sent, and the rest of the write is not. */
			done++;
			return (ssize_t)done;
		}
	}

	/* Shows the last run. */
	tty_echo(tty, (const char *)pending, pending_used);

	/* Reports the bytes written. */
	return (ssize_t)size;
}

/*
 * Queues a run of bytes for the master of a pseudo terminal under the
 * slave's output flags.
 *
 * What one byte becomes is queued as a unit, so that a newline and its
 * carriage return are not split by a full queue.
 */
static ssize_t
tty_output_pty(
	struct tty *tty,
	struct pty_pair *pair,
	struct file *file,
	const uint8_t *bytes,
	size_t size,
	int echo)
{
	struct tty_output_step step;
	size_t done;
	unsigned oflag;
	unsigned column;
	int nonblocking;
	int error;
	ssize_t written;

	/* Queues the bytes each byte is sent as, one byte at a time. */
	done = 0;
	while (done < size) {
		nonblocking = tty_output_nonblocking(file);

		/* Reads the flags and the column the byte is processed against. */
		tty_output_snapshot(tty, &oflag, &column);
		tty_output_process(oflag, &column, bytes[done], &step);

		/* A byte that is dropped (a carriage return at column 0 under ONOCR) queues nothing. */
		if (step.length != 0) {
			written = pty_output_bytes(pair, step.bytes, step.length, nonblocking);

			/* Nothing was queued: reports what was written before, or why not. */
			if (written <= 0) {
				if (done != 0)
					return (ssize_t)done;
				if (written < 0)
					return written;
				return -EAGAIN;
			}

			/* Part of the byte's bytes were queued before the end of the wait; the byte counts as written. */
			if (written != (ssize_t)step.length) {
				tty_output_set_column(tty, oflag, column);
				done++;
				return (ssize_t)done;
			}
		}

		/* The byte is on its way, so the column moves with it. */
		tty_output_set_column(tty, oflag, column);
		done++;

		/* An echo and a file that must not sleep do not wait out a delay. */
		if (echo || step.delay_milliseconds == 0)
			continue;

		/* A file that must not sleep does not wait either; its flags may have changed. */
		nonblocking = tty_output_nonblocking(file);
		if (nonblocking)
			continue;

		/* Waits out the delay; a signal ends the write with what was sent. */
		error = tty_output_sleep(tty, step.delay_milliseconds);
		if (error != 0)
			return (ssize_t)done;
	}

	/* Reports the bytes written. */
	return (ssize_t)done;
}

/*
 * Reads from a virtual console.
 */
ssize_t
tty_vt_read(
	unsigned vt,
	struct file *file,
	void *buffer,
	size_t size)
{
	/* Rejects an unknown console. */
	if (vt >= TTY_VT_COUNT)
		return -ENODEV;

	/* Returns the computed result. */
	return tty_instance_read(&console_ttys[vt], file, buffer, size);
}

/*
 * Writes to a virtual console.
 */
ssize_t
tty_vt_write(
	unsigned vt,
	struct file *file,
	const void *buffer,
	size_t size)
{
	/* Rejects an unknown console. */
	if (vt >= TTY_VT_COUNT)
		return -ENODEV;

	/* Returns the computed result. */
	return tty_instance_write(&console_ttys[vt], file, buffer, size);
}

/*
 * Reports the readiness of a virtual console.
 */
int
tty_vt_poll(
	unsigned vt,
	struct file *file,
	short events,
	short *revents)
{
	/* Rejects an unknown console. */
	if (vt >= TTY_VT_COUNT)
		return ENODEV;

	/* Returns the computed result. */
	return tty_instance_poll(&console_ttys[vt], file, events, revents);
}

/*
 * Reports who a pseudo terminal belongs to.
 *
 * The node under /dev/pts is made afresh each time it is looked up, so the
 * ownership is kept with the terminal itself and read back from here.
 */
int
tty_pty_attr_get(
	unsigned index,
	uid_t *uid,
	gid_t *gid,
	mode_t *mode)
{
	struct pty_pair *pair;
	unsigned long irq;
	int error;

	/* Rejects an index that names no terminal. */
	if (index >= PTY_MAX)
		return ENODEV;
	pair = &pty_pairs[index];
	irq = spin_lock_irqsave(&pty_registry_lock);

	/* Handles a terminal that is not in use. */
	if (!pair->active) {
		error = ENODEV;
	} else {
		if (uid != NULL)
			*uid = pair->owner_uid;
		if (gid != NULL)
			*gid = pair->owner_gid;
		if (mode != NULL)
			*mode = pair->owner_mode;
		error = 0;
	}
	spin_unlock_irqrestore(&pty_registry_lock, irq);

	/* Reports the outcome of the request. */
	return error;
}

/*
 * Changes who a pseudo terminal belongs to.
 *
 * Each of the three is changed only when it is given, because chmod and
 * chown each name one of them and must leave the others alone.
 */
int
tty_pty_attr_set(
	unsigned index,
	const uid_t *uid,
	const gid_t *gid,
	const mode_t *mode)
{
	struct pty_pair *pair;
	unsigned long irq;
	int error;

	/* Rejects an index that names no terminal. */
	if (index >= PTY_MAX)
		return ENODEV;
	pair = &pty_pairs[index];
	irq = spin_lock_irqsave(&pty_registry_lock);

	/* Handles a terminal that is not in use. */
	if (!pair->active) {
		error = ENODEV;
	} else {
		if (uid != NULL)
			pair->owner_uid = *uid;
		if (gid != NULL)
			pair->owner_gid = *gid;
		if (mode != NULL)
			pair->owner_mode = *mode & 07777U;
		error = 0;
	}
	spin_unlock_irqrestore(&pty_registry_lock, irq);

	/* Reports the outcome of the request. */
	return error;
}

/*
 * Reports the terminal a process was given when it started a session.
 *
 * This is what /dev/tty names.  A program whose input was redirected still
 * reaches the person through it, which is why asking for a password opens
 * this rather than reading standard input.
 */
static struct tty *
tty_controlling(
	void)
{
	struct process *process;
	struct tty *tty;
	uint64_t generation;

	process = curthread != NULL ? curthread->proc : NULL;

	/* Handles the process availability. */
	if (process == NULL)
		return NULL;

	/* Handles a failed snapshot operation. */
	if (process_controlling_tty_snapshot(process, &tty, &generation) != 0)
		return NULL;

	/* Handles a process that has no controlling terminal. */
	if (tty == NULL)
		return NULL;

	/*
	 * The terminal may have been given up and handed to somebody else
	 * between the snapshot and here, which the generation catches.
	 */
	if (!process_controlling_tty_matches(process, tty, generation))
		return NULL;

	/* Returns the computed result. */
	return tty;
}

/*
 * Opens the controlling terminal.
 *
 * A process without one has nothing to open, which is the difference this
 * device exists to report: ENXIO tells a caller to fall back rather than
 * leaving it reading a descriptor that will never answer.
 */
int
tty_controlling_open(
	struct file *file)
{
	(void)file;

	/* Handles a process with no controlling terminal. */
	if (tty_controlling() == NULL)
		return ENXIO;

	/* Reports successful completion. */
	return 0;
}

/*
 * Reads from the controlling terminal.
 */
ssize_t
tty_controlling_read(
	struct file *file,
	void *buffer,
	size_t size)
{
	struct tty *tty;

	tty = tty_controlling();

	/* Handles a terminal given up since the file was opened. */
	if (tty == NULL)
		return -ENXIO;

	/* Returns the computed result. */
	return tty_instance_read(tty, file, buffer, size);
}

/*
 * Writes to the controlling terminal.
 */
ssize_t
tty_controlling_write(
	struct file *file,
	const void *buffer,
	size_t size)
{
	struct tty *tty;

	tty = tty_controlling();

	/* Handles a terminal given up since the file was opened. */
	if (tty == NULL)
		return -ENXIO;

	/* Returns the computed result. */
	return tty_instance_write(tty, file, buffer, size);
}

/*
 * Handles a control request on the controlling terminal.
 */
int
tty_controlling_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	struct tty *tty;

	tty = tty_controlling();

	/* Handles a terminal given up since the file was opened. */
	if (tty == NULL)
		return ENXIO;

	/* Returns the computed result. */
	return tty_ioctl_instance(tty, file, request, argument);
}

/*
 * Reports the readiness of the controlling terminal.
 */
int
tty_controlling_poll(
	struct file *file,
	short events,
	short *revents)
{
	struct tty *tty;

	tty = tty_controlling();

	/* Handles a terminal given up since the file was opened. */
	if (tty == NULL)
		return ENXIO;

	/* Returns the computed result. */
	return tty_instance_poll(tty, file, events, revents);
}

/*
 * Reads from the first virtual console.
 */
ssize_t
tty_console_read(
	struct file *f,
	void *b,
	size_t n)
{
	ssize_t result;

	result = tty_vt_read(0, f, b, n);
	return result;
}

/*
 * Writes to the first virtual console.
 */
ssize_t
tty_console_write(
	struct file *f,
	const void *b,
	size_t n)
{
	ssize_t result;

	result = tty_vt_write(0, f, b, n);
	return result;
}

/*
 * Handles a control request on the first virtual console.
 */
int
tty_console_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	int error;

	/* Reports the failure. */
	error = tty_vt_ioctl(0, file, request, argument);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Handles a control request on a virtual console.
 */
int
tty_vt_ioctl(
	unsigned vt,
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	int error;

	if (vt >= TTY_VT_COUNT)
		return ENODEV;

	/* Reports the failure. */
	error = tty_ioctl_instance(&console_ttys[vt], file, request, argument);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reports the readiness of the first virtual console.
 */
int
tty_console_poll(
	struct file *file,
	short events,
	short *revents)
{
	int error;

	/* Reports the failure. */
	error = tty_vt_poll(0, file, events, revents);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reports the readiness of a terminal.
 */
static int
tty_instance_poll(
	struct tty *tty,
	struct file *file,
	short events,
	short *revents)
{
	short result;
	unsigned long irq;
	int readable;

	result = 0;

	(void)file;

	/* Rejects a missing terminal or result. */
	if (tty == NULL || revents == NULL)
		return EINVAL;

	/* Readable with a completed line or an input byte; writable unless flow-stopped. */
	irq = spin_lock_irqsave(&tty->lock);

	if ((tty->termios.c_lflag & ICANON) != 0)
		readable = tty->line_used != 0;
	else
		readable = tty->input_used != 0;
	if (readable)
		result |= events & (POLLIN | POLLRDNORM);
	if (!tty->output_stopped)
		result |= events & (POLLOUT | POLLWRNORM);

	spin_unlock_irqrestore(&tty->lock, irq);

	*revents = result;

	/* Reports the readiness. */
	return 0;
}

/*
 * Makes the first console the controlling terminal of a session leader.
 */
void
tty_attach_console(
	struct process *process)
{
	if (process == NULL || process == &process0)
		return;
	(void)tty_assign_controlling(&console_ttys[0], process);
}

/*
 * Detaches a process from its controlling terminal.
 *
 * A session leader's exit releases the terminal from the whole session
 * and hangs up the foreground group.
 */
void
tty_detach_process(
	struct process *process)
{
	struct tty *tty;
	uint64_t generation;
	pid_t session;
	pid_t pgrp;
	unsigned long irq;

	session = 0;
	pgrp = 0;

	/* Ignores a process without a controlling terminal. */
	if (process == NULL)
		return;
	if (process_controlling_tty_snapshot(process, &tty, &generation) != 0)
		return;
	if (tty == NULL)
		return;

	/* A stale association only needs the process side cleared. */
	irq = spin_lock_irqsave(&tty->lock);

	if (tty->association_generation != generation) {
		spin_unlock_irqrestore(&tty->lock, irq);
		process_controlling_tty_detach_one(process, tty, generation);
		return;
	}

	/* The session leader releases the terminal from the session. */
	if (tty->session == process->pid && process->session == process->pid) {
		session = tty->session;
		pgrp = tty->foreground_pgrp;
		tty->session = 0;
		tty->foreground_pgrp = 0;
		tty_advance_association_locked(tty);
	}

	spin_unlock_irqrestore(&tty->lock, irq);

	if (session != 0)
		process_controlling_tty_detach_session(session, tty, generation);
	else
		process_controlling_tty_detach_one(process, tty, generation);

	/* Hangs up the foreground group of a released terminal. */
	if (session > 0 && pgrp > 0) {
		(void)process_signal_pgrp(session, pgrp, SIGHUP);
		(void)process_signal_pgrp(session, pgrp, SIGCONT);
	}
}

/*
 * Tests whether a pseudo terminal pair is in use.
 */
int
tty_pty_exists(
	unsigned index)
{
	unsigned result;
	unsigned long irq;

	/* Rejects an unknown pair. */
	if (index >= PTY_MAX)
		return 0;

	/* Samples the active flag under the pair lock. */
	irq = spin_lock_irqsave(&pty_pairs[index].lock);

	result = pty_pairs[index].active;

	spin_unlock_irqrestore(&pty_pairs[index].lock, irq);

	/* Reports the sampled flag. */
	return (int)result;
}

/*
 * Lists the pseudo terminal pairs in use, reporting their count.
 */
unsigned
tty_pty_snapshot(
	unsigned *indices,
	unsigned capacity)
{
	unsigned count;
	unsigned i;

	count = 0;

	/* Records each active index that fits. */
	for (i = 0; i < PTY_MAX; i++) {
		if (tty_pty_exists(i)) {
			if (indices != NULL && count < capacity)
				indices[count] = i;
			count++;
		}
	}

	/* Reports the total. */
	return count;
}

/*
 * Initializes the pseudo terminal pairs and registers the ptmx device.
 */
int
tty_pty_register(
	void)
{
	unsigned i;
	struct pty_pair *pair;
	int error;

	/* Initializes every pair inactive with default settings. */
	spin_init(&pty_registry_lock, LOCK_RANK_TTY, "pty registry");
	for (i = 0; i < PTY_MAX; i++) {
		pair = &pty_pairs[i];
		kern_memset(pair, 0, sizeof(*pair));
		pair->index = i;
		spin_init(&pair->lock, LOCK_RANK_TTY, "pty pair");
		waitq_init(&pair->output_waitq, "pty master output");
		spin_init(&pair->slave.lock, LOCK_RANK_TTY, "pty slave");
		waitq_init(&pair->slave.read_waitq, "pty slave input");
		waitq_init(&pair->slave.write_waitq, "pty slave output flow");
		tty_default_termios(&pair->slave.termios);
		pair->slave.association_generation = 1;
	}

	/* Reports why the registration failed. */
	error = cdev_register("ptmx", 0x00010001U, &pty_ptmx_ops, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

#ifdef KERN_TTY_TEST
/*
 * Tests that a VLNEXT-quoted VSTOP reaches the input as a plain byte.
 */
int
tty_test_vlnext_ixon(
	void)
{
	struct tty tty;
	struct tty_input_result result;
	uint8_t stop;

	/* VLNEXT arms the quote without adding to the line. */
	kern_memset(&tty, 0, sizeof(tty));
	tty_default_termios(&tty.termios);
	stop = tty.termios.c_cc[VSTOP];
	tty_input_byte_locked(&tty, tty.termios.c_cc[VLNEXT], &result);
	if (!tty.literal_next || tty.input_used != 0)
		return 0;

	/* The quoted VSTOP is input, not flow control. */
	tty_input_byte_locked(&tty, stop, &result);
	if (tty.literal_next)
		return 0;
	if (tty.output_stopped)
		return 0;
	if (tty.input_used != 1 || tty.line_used != 0)
		return 0;
	if (tty.input[tty.input_tail] != stop)
		return 0;
	return 1;
}
#endif

/* Discards every queued and partially edited input byte. */
static void
tty_flush_input_locked(
	struct tty *tty)
{
	tty->input_head = 0;
	tty->input_tail = 0;
	tty->input_used = 0;
	tty->line_used = 0;
	tty->literal_next = 0;
}

/* Fills in the default terminal settings. */
static void
tty_default_termios(
	struct termios *termios)
{
	kern_memset(termios, 0, sizeof(*termios));
	kern_memset(termios->c_cc, TTY_VDISABLE, sizeof(termios->c_cc));
	termios->c_iflag = ICRNL | IXON;
	termios->c_oflag = OPOST | ONLCR;
	termios->c_cflag = CREAD | CS8 | CLOCAL;
	termios->c_lflag = ECHO | ECHOE | ECHOK | ECHOCTL | ICANON | IEXTEN |
	    ISIG;
	termios->c_cc[VINTR] = 3;
	termios->c_cc[VQUIT] = 28;
	termios->c_cc[VERASE] = 8;
	termios->c_cc[VKILL] = 21;
	termios->c_cc[VEOF] = 4;
	termios->c_cc[VSTART] = 17;
	termios->c_cc[VSTOP] = 19;
	termios->c_cc[VSUSP] = 26;
	termios->c_cc[VWERASE] = 23;
	termios->c_cc[VLNEXT] = 22;
	termios->c_cc[VREPRINT] = 18;
	termios->c_cc[VMIN] = 1;
	termios->c_cc[VTIME] = 0;
	termios->c_ispeed = B9600;
	termios->c_ospeed = B9600;
}

#define CONSOLE_BLANK_MAX	256U

/*
 * Reports the live console row count.
 */
static unsigned
tty_console_rows(void)
{
	unsigned console_columns;
	unsigned console_rows;

	kern_text_get_size(&console_columns, &console_rows);
	return console_rows;
}

/*
 * Reports the live console column count.
 */
static unsigned
tty_console_columns(void)
{
	unsigned console_columns;
	unsigned console_rows;

	kern_text_get_size(&console_columns, &console_rows);
	return console_columns;
}

/*
 * Writes a bounded byte run through the console character path.
 */
static void
tty_console_puts(
	const char *bytes,
	unsigned length)
{
	unsigned index;

	/* Emits every byte in order. */
	for (index = 0; index < length; index++)
		kern_text_putc((unsigned char)bytes[index]);
}

/*
 * Clears a span of one row by writing spaces. The console interface has
 * no separate clear operation.
 */
static void
tty_clear_span(
	unsigned row,
	unsigned column,
	unsigned count)
{
	char blanks[CONSOLE_BLANK_MAX + 1U];
	unsigned index;

	/* Bounds the span to one write. */
	if (count > CONSOLE_BLANK_MAX)
		count = CONSOLE_BLANK_MAX;

	/* Fills the span with spaces. */
	for (index = 0; index < count; index++)
		blanks[index] = ' ';
	blanks[count] = '\0';
	kern_text_write(row, column, KERN_TEXT_ATTRIB_NORMAL, blanks);
}

/* Carries out a finished control sequence on the HAL console. */
static void
tty_console_csi(
	unsigned vt)
{
	struct tty_csi_parser *parser;
	unsigned state_row;
	unsigned state_column;
	int state_shown;
	unsigned columns;
	unsigned rows;
	unsigned amount;
	int amount_present;
	unsigned row;
	unsigned column;

	/*
	 * Reads the first parameter, which the one-parameter commands use as
	 * a count or a selector and which defaults to one.
	 */
	parser = &console_escape[vt];
	amount = tty_csi_parameter(parser, 0U, 1U);
	amount_present = tty_csi_parameter_present(parser, 0U);

	/* Reads the grid size and the cursor the command starts from. */
	kern_text_get_size(&columns, &rows);
	kern_text_get_cursor(&state_row, &state_column, &state_shown);

	/* Carries out the minimal ANSI cursor, erase and rendition set every HAL console shares. */
	switch (parser->command) {
	case 'H':
	case 'f':
		/* Moves to the row and column the sequence names, counted from one. */
		tty_csi_position(parser, rows, columns, &row, &column);
		(void)kern_text_set_cursor(row, column);
		break;
	case 'J':
		/* Blanks the whole screen, which leaves only plain cells. */
		if (amount == 2U) {
			for (row = 0; row < rows; row++)
				tty_clear_span(row, 0U, columns);
			(void)kern_text_set_cursor(0U, 0U);
			console_attribute_marked[vt] = 0;
		}

		break;
	case 'm':
		/* Changes the rendition later text is written with. */
		tty_csi_attribute_apply(&console_attribute[vt], parser);
		break;
	case 'A':
		/* Moves up, stopping at the first row. */
		if (amount < state_row)
			state_row = state_row - amount;
		else
			state_row = 0U;
		(void)kern_text_set_cursor(state_row, state_column);
		break;
	case 'B':
		/* Moves down, stopping at the last row. */
		state_row += amount;
		if (state_row >= rows)
			state_row = rows - 1U;
		(void)kern_text_set_cursor(state_row, state_column);
		break;
	case 'C':
		/* Moves right, stopping at the last column. */
		state_column += amount;
		if (state_column >= columns)
			state_column = columns - 1U;
		(void)kern_text_set_cursor(state_row, state_column);
		break;
	case 'D':
		/* Moves left, stopping at the first column. */
		if (amount < state_column)
			state_column = state_column - amount;
		else
			state_column = 0U;
		(void)kern_text_set_cursor(state_row, state_column);
		break;
	case 'G':
		/* Moves to a column of the same row, counted from one. */
		if (amount == 0U)
			state_column = 0U;
		else
			state_column = amount - 1U;
		if (state_column >= columns)
			state_column = columns - 1U;
		(void)kern_text_set_cursor(state_row, state_column);
		break;
	case 'K':
		/* Erases the whole row for 2, and from the cursor to the row's end for none or 0. */
		if (amount == 2U) {
			tty_clear_span(state_row, 0U, columns);
			(void)kern_text_set_cursor(state_row, state_column);
		} else if (!amount_present || amount == 0U) {
			tty_clear_span(state_row, state_column,
				       columns - state_column);
		}

		break;
	default:
		/* A command the console does not know changes nothing. */
		break;
	}
}

/* Writes a run of text in the console's rendition. */
static void
tty_console_text(
	unsigned vt,
	const char *bytes,
	unsigned length)
{
	uint8_t attribute;
	unsigned index;

	/* Computes the attribute byte the text is written with. */
	attribute = tty_csi_attribute_byte(&console_attribute[vt]);

	/* Plain text on a screen of plain cells needs no attribute of its own. */
	if (attribute == KERN_TEXT_ATTRIB_NORMAL && !console_attribute_marked[vt]) {
		tty_console_puts(bytes, length);
		return;
	}

	/*
	 * Any other text marks the screen as holding attributes, so that plain
	 * text written over these cells later sets its attribute back.
	 */
	if (attribute != KERN_TEXT_ATTRIB_NORMAL)
		console_attribute_marked[vt] = 1;

	/* Writes each byte with the attribute. */
	for (index = 0; index < length; index++)
		tty_console_attributed_byte(bytes[index], attribute);
}

/* Writes one byte at the cursor and gives the cell it fills an attribute. */
static void
tty_console_attributed_byte(
	char byte,
	uint8_t attribute)
{
	char cell[2];
	unsigned columns;
	unsigned rows;
	unsigned before_row;
	unsigned before_column;
	unsigned after_row;
	unsigned after_column;
	int shown;

	/*
	 * A control byte, or one byte of a multi-byte character, cannot be
	 * rewritten alone in its cell, so it goes through without an attribute.
	 */
	if ((unsigned char)byte < 0x20U || (unsigned char)byte > 0x7eU) {
		kern_text_putc((unsigned char)byte);
		return;
	}

	/* Notes the cell the byte is about to fill; a board with no display reports nothing. */
	columns = 0;
	rows = 0;
	before_row = 0;
	before_column = 0;
	kern_text_get_size(&columns, &rows);
	kern_text_get_cursor(&before_row, &before_column, &shown);

	/*
	 * Writes the byte through the character path, which wraps and
	 * scrolls, and which mirrors the byte to a serial line on a board
	 * that has one.
	 */
	kern_text_putc((unsigned char)byte);

	/*
	 * A byte in the last column wraps the cursor to the next row.  On the
	 * last row the wrap scrolls instead and the cursor stays on its row,
	 * and the filled cell has moved up one row with the scroll.
	 */
	after_row = before_row;
	after_column = before_column;
	kern_text_get_cursor(&after_row, &after_column, &shown);
	if (before_column + 1U >= columns && after_row == before_row) {
		/* The filled cell scrolled off a one-row grid. */
		if (before_row == 0U)
			return;

		/* Follows the filled cell up one row. */
		before_row--;
	}

	/* Rewrites the filled cell with the same byte and the attribute. */
	cell[0] = byte;
	cell[1] = '\0';
	kern_text_write(before_row, before_column, attribute, cell);
}

/* Tells whether a byte is shown as it is when no escape sequence is open. */
static int
tty_render_is_text(
	unsigned char byte)
{
	/* An escape starts a sequence. */
	if (byte == 0x1bU)
		return 0;

	/* NUL is a fill character and shows nothing. */
	if (byte == 0x00U)
		return 0;

	/* So is DEL. */
	if (byte == 0x7fU)
		return 0;

	/* Any other byte is shown. */
	return 1;
}

/* Renders bytes on the HAL console, reading escape sequences across calls. */
static void
tty_render(
	unsigned vt,
	const char *bytes,
	size_t length)
{
	static const char escape = '\033';
	struct tty_csi_parser *parser;
	enum tty_csi_result meaning;
	size_t index;
	size_t start;
	int is_text;
	char byte;

	/* Ignores an empty write. */
	if (length == 0)
		return;

	/* Reads text runs and escape sequences in order. */
	parser = &console_escape[vt];
	index = 0;
	while (index < length) {
		/* Finds the run of text before the next escape while no sequence is open. */
		if (parser->state == TTY_CSI_GROUND) {
			start = index;
			while (index < length) {
				is_text = tty_render_is_text((unsigned char)bytes[index]);
				if (!is_text)
					break;

				/* The byte is text, so the run goes on. */
				index++;
			}

			/* Writes the run in one go. */
			if (index != start)
				tty_console_text(vt, bytes + start, (unsigned)(index - start));

			/* Stops at the end of the write. */
			if (index == length)
				break;

			/*
			 * A NUL or DEL shows nothing, as on a VT100, and is what the
			 * fill characters of the output flags are made of.
			 */
			if (bytes[index] == 0x00 || bytes[index] == 0x7f) {
				index++;
				continue;
			}
		}

		/* Feeds one byte of an escape sequence to the console's reader. */
		byte = bytes[index];
		index++;
		meaning = tty_csi_feed(parser, (unsigned char)byte);

		/* Carries out what the byte meant to the reader. */
		switch (meaning) {
		case TTY_CSI_PLAIN:
			/* Shows a text byte. */
			tty_console_text(vt, &byte, 1U);
			break;
		case TTY_CSI_LITERAL:
			/* Shows an escape that starts no control sequence, and the byte after it. */
			tty_console_text(vt, &escape, 1U);
			tty_console_text(vt, &byte, 1U);
			break;
		case TTY_CSI_COMMAND:
			/* Carries out the finished sequence. */
			tty_console_csi(vt);
			break;
		default:
			/* An unfinished or dropped sequence shows nothing. */
			break;
		}
	}
}

/* Appends output to a console's history and renders it when active. */
static void
tty_echo(
	struct tty *tty,
	const char *bytes,
	size_t length)
{
	unsigned vt;
	unsigned long irq;
	size_t drop;

	/* Ignores a pseudo terminal or an empty write. */
	vt = (unsigned)(tty - console_ttys);
	if (vt >= TTY_VT_COUNT || length == 0)
		return;

	/* Keeps the newest history, dropping the oldest to make room. */
	irq = spin_lock_irqsave(&console_output_lock);

	if (length >= TTY_VT_HISTORY) {
		bytes += length - TTY_VT_HISTORY;
		length = TTY_VT_HISTORY;
		vt_history_used[vt] = 0;
	} else if (vt_history_used[vt] + length > TTY_VT_HISTORY) {
		drop = vt_history_used[vt] + length - TTY_VT_HISTORY;
		kern_memmove(vt_history[vt], vt_history[vt] + drop,
		    vt_history_used[vt] - drop);
		vt_history_used[vt] -= drop;
	}

	kern_memcpy(vt_history[vt] + vt_history_used[vt], bytes, length);
	vt_history_used[vt] += length;
	if (vt == active_vt)
		tty_render(vt, bytes, length);

	spin_unlock_irqrestore(&console_output_lock, irq);
}

/* Names the queue slot that lies a number of bytes after the oldest byte. */
static unsigned
tty_input_index(
	const struct tty *tty,
	unsigned offset)
{
	/* Reports the slot, wrapping around the ring. */
	return (tty->input_tail + offset) % TTY_INPUT_MAX;
}

/* Tests whether a queue slot is marked in one of the queue's mark maps. */
static unsigned
tty_input_mark(
	const uint8_t *marks,
	unsigned index)
{
	/* Each byte of the map carries the marks of eight slots. */
	if ((marks[index / 8U] & (1U << (index % 8U))) == 0)
		return 0;

	/* Reports a marked slot. */
	return 1;
}

/* Sets or clears the mark of a queue slot in one of the queue's mark maps. */
static void
tty_input_set_mark(
	uint8_t *marks,
	unsigned index,
	unsigned marked)
{
	uint8_t bit;

	/* Each byte of the map carries the marks of eight slots. */
	bit = (uint8_t)(1U << (index % 8U));

	/* Records whether the slot is marked. */
	if (marked) {
		marks[index / 8U] |= bit;
	} else {
		marks[index / 8U] &= (uint8_t)~bit;
	}
}

/*
 * Adds a byte at the end of the input queue.
 *
 * The caller has made sure there is room.  The byte belongs to no completed
 * line yet, so it is unmarked.  The caller wakes the readers when the byte
 * makes something readable.
 */
static void
tty_input_append_locked(
	struct tty *tty,
	uint8_t byte)
{
	/* Stores the byte in the next free slot, without marks. */
	tty->input[tty->input_head] = byte;
	tty_input_set_mark(tty->input_ends_line, tty->input_head, 0);
	tty_input_set_mark(tty->input_ends_file, tty->input_head, 0);

	/* Makes the slot part of the queue. */
	tty->input_head = (tty->input_head + 1U) % TTY_INPUT_MAX;
	tty->input_used++;
}

/*
 * Takes the oldest byte off the input queue.
 *
 * The caller has made sure the queue is not empty.  A byte taken from a
 * completed line shortens the completed lines with it, so line_used never
 * counts more bytes than the queue holds, whichever mode the reader is in.
 */
static uint8_t
tty_input_take_locked(
	struct tty *tty)
{
	uint8_t byte;

	/* Reads the byte and frees its slot. */
	byte = tty->input[tty->input_tail];
	tty->input_tail = (tty->input_tail + 1U) % TTY_INPUT_MAX;
	tty->input_used--;

	/* The byte belonged to a completed line while any is left. */
	if (tty->line_used != 0)
		tty->line_used--;

	/* Reports the byte taken. */
	return byte;
}

/* Reads the last byte of the line being edited, which is not empty. */
static uint8_t
tty_edit_last(
	const struct tty *tty)
{
	unsigned index;

	/* The last byte of the line is the newest byte of the queue. */
	index = (tty->input_head + TTY_INPUT_MAX - 1U) % TTY_INPUT_MAX;

	/* Reports the byte. */
	return tty->input[index];
}

/* Takes back the last byte of the line being edited, which is not empty. */
static uint8_t
tty_edit_remove_last_locked(
	struct tty *tty)
{
	uint8_t erased;

	/* Frees the newest slot of the queue. */
	tty->input_head = (tty->input_head + TTY_INPUT_MAX - 1U) % TTY_INPUT_MAX;
	tty->input_used--;
	erased = tty->input[tty->input_head];

	/* Reports the byte taken back, for the echo that rubs it out. */
	return erased;
}

/*
 * Completes the line being edited, whose last byte was just added.
 *
 * That byte is the newline, VEOL or VEOF that ended the line, or, when the
 * line is passed on unterminated, its last byte of text.  The line becomes
 * readable by a canonical reader.
 */
static void
tty_end_line_locked(
	struct tty *tty,
	unsigned ends_file)
{
	unsigned index;

	/*
	 * Marks the end of the line, and whether it is an end of file, on the
	 * newest byte of the queue: a canonical read stops after a byte that
	 * ends a line and drops one that ends a file.
	 */
	index = (tty->input_head + TTY_INPUT_MAX - 1U) % TTY_INPUT_MAX;
	tty_input_set_mark(tty->input_ends_line, index, 1);
	tty_input_set_mark(tty->input_ends_file, index, ends_file);

	/* The whole queue is now completed lines, so readers can have them. */
	tty->line_used = tty->input_used;
	waitq_wake_all(&tty->read_waitq);
}

/* Tests whether a byte is an enabled control character. */
static int
tty_cc_matches(
	const struct tty *tty,
	unsigned index,
	uint8_t byte)
{
	if (tty->termios.c_cc[index] == TTY_VDISABLE)
		return 0;
	if (byte != tty->termios.c_cc[index])
		return 0;
	return 1;
}

/* Appends a byte to the pending echo. */
static void
tty_echo_append(
	struct tty_input_result *result,
	uint8_t byte)
{
	if (result->echo_length < sizeof(result->echo)) {
		result->echo[result->echo_length] = byte;
		result->echo_length++;
	}
}

/* Echoes a byte, showing a control character as caret notation. */
static void
tty_echo_character(
	const struct tty *tty,
	struct tty_input_result *result,
	uint8_t byte)
{
	if ((tty->termios.c_lflag & ECHOCTL) != 0 &&
	    ((byte < 0x20U && byte != '\n' && byte != '\t') || byte == 0x7fU)) {
		tty_echo_append(result, '^');
		if (byte == 0x7fU)
			tty_echo_append(result, '?');
		else
			tty_echo_append(result, (uint8_t)(byte + '@'));
	} else {
		tty_echo_append(result, byte);
	}
}

/* Echoes the erasure of a byte, wiping both columns of caret notation. */
static void
tty_echo_erase(
	const struct tty *tty,
	struct tty_input_result *result,
	uint8_t byte)
{
	unsigned width;

	/* A control byte was echoed as two characters. */
	if ((tty->termios.c_lflag & ECHOCTL) != 0 &&
	    ((byte < 0x20U && byte != '\n' && byte != '\t') || byte == 0x7fU))
		width = 2U;
	else
		width = 1U;

	/* Rubs out each echoed column. */
	while (width != 0) {
		tty_echo_append(result, '\b');
		tty_echo_append(result, ' ');
		tty_echo_append(result, '\b');
		width--;
	}
}

/*
 * Rings the bell for a byte the full input queue cannot take.
 *
 * The byte is discarded.  POSIX leaves a full queue ({MAX_INPUT}) and an
 * overlong line ({MAX_CANON}) to the implementation; BSD and Linux discard
 * the byte and, under their default IMAXBEL, ring the bell.  This termios has
 * no IMAXBEL, so the bell is rung when input is echoed.  No line runs into
 * the next one: the bytes already queued are kept as they are.
 */
static void
tty_echo_queue_full(
	const struct tty *tty,
	struct tty_input_result *result)
{
	/* Echoes the bell in place of the byte. */
	if ((tty->termios.c_lflag & ECHO) != 0)
		tty_echo_append(result, '\a');
}

/* Names what an unquoted byte typed in canonical mode does to the line. */
static enum tty_edit_action
tty_canonical_action(
	const struct tty *tty,
	uint8_t byte)
{
	int matches;

	/* VERASE takes back the last byte of the line. */
	matches = tty_cc_matches(tty, VERASE, byte);
	if (matches)
		return TTY_EDIT_ERASE;

	/* VKILL takes back the whole line. */
	matches = tty_cc_matches(tty, VKILL, byte);
	if (matches)
		return TTY_EDIT_KILL;

	/* VWERASE and VREPRINT are extensions, honoured under IEXTEN. */
	if ((tty->termios.c_lflag & IEXTEN) != 0) {
		matches = tty_cc_matches(tty, VWERASE, byte);
		if (matches)
			return TTY_EDIT_WORD_ERASE;

		/* VREPRINT shows the line again. */
		matches = tty_cc_matches(tty, VREPRINT, byte);
		if (matches)
			return TTY_EDIT_REPRINT;
	}

	/* VEOF ends the line as an end of file. */
	matches = tty_cc_matches(tty, VEOF, byte);
	if (matches)
		return TTY_EDIT_END_FILE;

	/* A newline ends the line. */
	if (byte == '\n')
		return TTY_EDIT_END_LINE;

	/* So does VEOL. */
	matches = tty_cc_matches(tty, VEOL, byte);
	if (matches)
		return TTY_EDIT_END_LINE;

	/* Anything else is text of the line. */
	return TTY_EDIT_TEXT;
}

/* Takes back the trailing blanks of the line being edited, then the word before them. */
static void
tty_erase_word_locked(
	struct tty *tty,
	struct tty_input_result *result)
{
	unsigned rub_out;
	uint8_t last;
	uint8_t erased;

	/* Each byte taken back is rubbed out on the screen under ECHOE. */
	rub_out = 0;
	if ((tty->termios.c_lflag & (ECHO | ECHOE)) == (ECHO | ECHOE))
		rub_out = 1;

	/* Takes back the blanks at the end of the line. */
	while (tty->input_used != tty->line_used) {
		last = tty_edit_last(tty);
		if (last != ' ' && last != '\t')
			break;

		/* Takes the byte back and rubs it out. */
		erased = tty_edit_remove_last_locked(tty);
		if (rub_out)
			tty_echo_erase(tty, result, erased);
	}

	/* Takes back the word before them, up to the previous blank. */
	while (tty->input_used != tty->line_used) {
		last = tty_edit_last(tty);
		if (last == ' ' || last == '\t')
			break;

		/* Takes the byte back and rubs it out. */
		erased = tty_edit_remove_last_locked(tty);
		if (rub_out)
			tty_echo_erase(tty, result, erased);
	}
}

/*
 * Edits the line being typed with one byte in canonical mode.
 *
 * The line is the end of the input queue, after the completed lines.  Text
 * is taken while the queue and the line each keep one byte free, so the
 * byte that ends the line always fits; a byte that does not fit is
 * discarded with the bell.
 */
static void
tty_canonical_byte_locked(
	struct tty *tty,
	uint8_t byte,
	int quoted,
	struct tty_input_result *result)
{
	enum tty_edit_action action;
	unsigned lflag;
	unsigned edit_length;
	unsigned ends_file;
	unsigned index;
	unsigned count;
	unsigned i;
	uint8_t erased;
	uint8_t bytes[TTY_INPUT_BYTES_MAX];

	/* The line being edited is what follows the completed lines. */
	lflag = tty->termios.c_lflag;
	edit_length = tty->input_used - tty->line_used;

	/* Names what the byte does; a quoted byte is only text. */
	action = TTY_EDIT_TEXT;
	if (!quoted)
		action = tty_canonical_action(tty, byte);

	/* Applies the byte to the line. */
	switch (action) {
	case TTY_EDIT_ERASE:
		/* Takes back the last byte typed, when the line has one. */
		if (edit_length == 0)
			break;

		/* Rubs the byte out on the screen under ECHOE. */
		erased = tty_edit_remove_last_locked(tty);
		if ((lflag & (ECHO | ECHOE)) == (ECHO | ECHOE))
			tty_echo_erase(tty, result, erased);

		break;
	case TTY_EDIT_KILL:
		/* Takes back the whole line: the queue ends with the completed lines. */
		tty->input_head = tty_input_index(tty, tty->line_used);
		tty->input_used = tty->line_used;
		if ((lflag & ECHOK) != 0)
			tty_echo_append(result, '\n');

		break;
	case TTY_EDIT_WORD_ERASE:
		/* Takes back the last word typed. */
		tty_erase_word_locked(tty, result);
		break;
	case TTY_EDIT_REPRINT:
		/* Shows the line again on a line of its own. */
		if ((lflag & ECHO) == 0)
			break;

		/* Starts a new screen line, then echoes each byte of the line. */
		tty_echo_append(result, '\n');
		for (i = 0; i < edit_length; i++) {
			index = tty_input_index(tty, tty->line_used + i);
			tty_echo_character(tty, result, tty->input[index]);
		}

		break;
	case TTY_EDIT_END_LINE:
	case TTY_EDIT_END_FILE:
		/* A queue without a free byte has no room even for the end of a line. */
		if (tty->input_used == TTY_INPUT_MAX) {
			tty_echo_queue_full(tty, result);
			break;
		}

		/*
		 * Keeps the newline, VEOL or VEOF as the last byte of the line
		 * and completes the line.  A VEOF is dropped by the canonical
		 * read and is not echoed.
		 */
		ends_file = 0;
		if (action == TTY_EDIT_END_FILE)
			ends_file = 1;

		/* Adds the end and hands the completed line to the readers. */
		tty_input_append_locked(tty, byte);
		tty_end_line_locked(tty, ends_file);
		if (!ends_file && (lflag & (ECHO | ECHONL)) != 0)
			tty_echo_append(result, byte);

		break;
	case TTY_EDIT_TEXT:
	default:
		/*
		 * PARMRK doubles a 0xff, which then takes two places in the
		 * queue and in the line.
		 */
		count = tty_input_data_bytes(tty->termios.c_iflag, byte, bytes);

		/* Text may not take the byte kept for the end of the line. */
		if (tty->input_used + count > TTY_INPUT_MAX - 1U ||
		    edit_length + count > TTY_CANON_MAX - 1U) {
			tty_echo_queue_full(tty, result);
			break;
		}

		/* Adds the byte to the line; it is echoed once however many places it takes. */
		for (i = 0;
		     i < count;
		     i++)
			tty_input_append_locked(tty, bytes[i]);

		/* Echoes the character once, however many places it took. */
		if ((lflag & ECHO) != 0)
			tty_echo_character(tty, result, byte);

		break;
	}
}

/*
 * Carries what was typed across a change between line and character input.
 *
 * Both modes read the one input queue, so a program that switches modes
 * while input is pending (a shell's line editor does, before every command)
 * finds every byte it would have found otherwise, in the order typed.
 * Leaving canonical mode only forgets where the lines end: the completed
 * lines, each with the VEOF that may have ended it, and the line being
 * edited become characters, so a pending end of file reaches a character
 * reader as the BSD line discipline delivers it (a line editor reads it as
 * end of file).  Entering canonical mode reads the pending characters as
 * typed lines, each ending at a newline or VEOL, or at VEOF as an end of
 * file; the rest is the line being edited.  A rest too long to be a
 * canonical line could never take its end, so it is passed on as a line of
 * its own and nothing is discarded.  termios already holds the new settings.
 */
static void
tty_switch_mode_locked(
	struct tty *tty,
	unsigned old_lflag)
{
	unsigned new_lflag;
	unsigned index;
	unsigned offset;
	int ends_line;
	int ends_file;
	uint8_t byte;

	new_lflag = tty->termios.c_lflag;

	/* Leaving canonical mode: every queued byte becomes a character. */
	if ((old_lflag & ICANON) != 0 && (new_lflag & ICANON) == 0) {
		tty->line_used = 0;
		return;
	}

	/* Entering canonical mode: the queued characters become lines. */
	if ((old_lflag & ICANON) == 0 && (new_lflag & ICANON) != 0) {
		tty->line_used = 0;
		for (offset = 0; offset < tty->input_used; offset++) {
			index = tty_input_index(tty, offset);
			byte = tty->input[index];

			/* A VEOF ends a line as an end of file. */
			ends_file = tty_cc_matches(tty, VEOF, byte);

			/* A newline ends a line, and so do VEOL and VEOF. */
			ends_line = tty_cc_matches(tty, VEOL, byte);
			if (byte == '\n' || ends_file)
				ends_line = 1;

			/* Marks the byte afresh; the lines end after the last end. */
			tty_input_set_mark(tty->input_ends_line, index, (unsigned)ends_line);
			tty_input_set_mark(tty->input_ends_file, index, (unsigned)ends_file);
			if (ends_line)
				tty->line_used = offset + 1U;
		}

		/* A rest that cannot take its end is a line of its own. */
		if (tty->input_used - tty->line_used >= TTY_CANON_MAX)
			tty_end_line_locked(tty, 0);
	}
}

/*
 * Asks the sender to stop when the input queue has filled up (IXOFF).
 *
 * The caller holds the terminal lock and sends the character after it
 * releases the lock.  The stop is asked for once; tty_input_unthrottle()
 * lets the sender go on when the queue has drained.
 */
static void
tty_ixoff_check_locked(
	struct tty *tty,
	struct tty_input_result *result)
{
	/* Only a terminal with IXOFF asks the sender to stop. */
	if ((tty->termios.c_iflag & IXOFF) == 0)
		return;

	/* A sender already asked to stop is not asked again. */
	if (tty->input_stopped_sent)
		return;

	/* The queue is not yet full enough to matter. */
	if (tty->input_used < TTY_IXOFF_HIGH)
		return;

	/* A disabled VSTOP cannot be sent. */
	if (tty->termios.c_cc[VSTOP] == TTY_VDISABLE)
		return;

	/* Records that the sender is stopped and hands the character to the caller. */
	tty->input_stopped_sent = 1;
	result->control_byte = tty->termios.c_cc[VSTOP];
	result->control_pending = 1;
}

/* Runs the line discipline on one input byte; the caller delivers the echo unlocked. */
static void
tty_input_byte_locked(
	struct tty *tty,
	uint8_t byte,
	struct tty_input_result *result)
{
	unsigned lflag;
	unsigned iflag;
	unsigned count;
	unsigned i;
	int quoted;
	int is_stop;
	int matches;
	uint8_t bytes[TTY_INPUT_BYTES_MAX];

	quoted = 0;

	/* Applies the input translations. */
	kern_memset(result, 0, sizeof(*result));
	if (byte == '\r') {
		if ((tty->termios.c_iflag & IGNCR) != 0)
			goto out;
		if ((tty->termios.c_iflag & ICRNL) != 0)
			byte = '\n';
	} else if (byte == '\n' && (tty->termios.c_iflag & INLCR) != 0) {
		byte = '\r';
	}

	if ((tty->termios.c_iflag & ISTRIP) != 0)
		byte &= 0x7fU;
	lflag = tty->termios.c_lflag;

	/*
	 * IXANY lets any character restart output that IXON stopped, other
	 * than the VSTOP that would stop it again.  A stop made by TCOOFF is
	 * not one IXON made, so no character restarts it.
	 */
	if ((tty->termios.c_iflag & (IXON | IXANY)) == (IXON | IXANY) &&
	    tty->output_stopped_by_ixon) {
		is_stop = 0;
		if (!tty->literal_next) {
			matches = tty_cc_matches(tty, VSTOP, byte);
			if (matches)
				is_stop = 1;
		}

		/* Restarts the output the way VSTART does; the character is then handled as usual. */
		if (!is_stop) {
			tty->output_stopped = 0;
			tty->output_stopped_by_ixon = 0;
			waitq_wake_all(&tty->write_waitq);
			result->flow_changed = 1;
			result->notify = 1;
		}
	}

	/*
	 * VLNEXT quotes every special character interpreted by the line
	 * discipline, including VSTOP/VSTART.  Resolve it before IXON so a
	 * quoted flow-control byte reaches the readable input stream.
	 */
	if ((lflag & IEXTEN) != 0 && tty->literal_next) {
		tty->literal_next = 0;
		quoted = 1;
	} else if ((lflag & IEXTEN) != 0 && tty_cc_matches(tty, VLNEXT, byte)) {
		tty->literal_next = 1;
		if ((lflag & ECHO) != 0) {
			tty_echo_append(result, '^');
			tty_echo_append(result, '\b');
		}

		result->notify = 1;
		goto out;
	}

	/*
	 * Software output flow control consumes unquoted VSTOP/VSTART as
	 * line-control characters.  VLNEXT-quoted bytes remain ordinary
	 * input.
	 */
	if (!quoted && (tty->termios.c_iflag & IXON) != 0 &&
	    tty_cc_matches(tty, VSTOP, byte)) {
		tty->output_stopped = 1;
		tty->output_stopped_by_ixon = 1;
		result->notify = 1;
		result->flow_changed = 1;
		result->output_stopped = 1;
		goto out;
	}

	if (!quoted && (tty->termios.c_iflag & IXON) != 0 &&
	    tty_cc_matches(tty, VSTART, byte)) {
		tty->output_stopped = 0;
		tty->output_stopped_by_ixon = 0;
		waitq_wake_all(&tty->write_waitq);
		result->notify = 1;
		result->flow_changed = 1;
		result->output_stopped = 0;
		goto out;
	}

	/* A signal character is echoed, flushes the input, and is reported. */
	if (!quoted && (lflag & ISIG) != 0) {
		if (tty_cc_matches(tty, VINTR, byte))
			result->signal_number = SIGINT;
		else if (tty_cc_matches(tty, VQUIT, byte))
			result->signal_number = SIGQUIT;
		else if (tty_cc_matches(tty, VSUSP, byte))
			result->signal_number = SIGTSTP;
		if (result->signal_number != 0) {
			result->signal_session = tty->session;
			result->signal_pgrp = tty->foreground_pgrp;
			if ((lflag & ECHO) != 0)
				tty_echo_character(tty, result, byte);
			if ((lflag & NOFLSH) == 0)
				tty_flush_input_locked(tty);
			result->notify = 1;
			goto out;
		}
	}

	/* Canonical mode edits the line; otherwise the byte is queued as is. */
	if ((lflag & ICANON) != 0) {
		tty_canonical_byte_locked(tty, byte, quoted, result);
	} else {
		/* PARMRK doubles a 0xff, which then takes two places in the queue. */
		iflag = tty->termios.c_iflag;
		count = tty_input_data_bytes(iflag, byte, bytes);

		/* A character is readable as soon as it is queued. */
		if (tty->input_used + count <= TTY_INPUT_MAX) {
			for (i = 0;
			     i < count;
			     i++)
				tty_input_append_locked(tty, bytes[i]);

			/* Wakes the readers and echoes the character once. */
			waitq_wake_all(&tty->read_waitq);
			if ((lflag & ECHO) != 0)
				tty_echo_character(tty, result, byte);
		}
	}

	/* The queue may have filled far enough to ask the sender to stop. */
	tty_ixoff_check_locked(tty, result);

	result->notify = 1;
out:
	result->output_flags = tty->termios.c_oflag;
	result->output_stopped = tty->output_stopped;
}

/* Tests whether a terminal is the controlling terminal of a process. */
static int
tty_process_controls(
	struct tty *tty,
	struct process *process)
{
	uint64_t generation;
	pid_t session;
	unsigned long irq;

	/* Rejects a missing terminal or process. */
	if (tty == NULL || process == NULL)
		return 0;

	/* The session and the association generation must both match. */
	irq = spin_lock_irqsave(&tty->lock);

	generation = tty->association_generation;
	session = tty->session;

	spin_unlock_irqrestore(&tty->lock, irq);

	if (session != process->session)
		return 0;
	if (!process_controlling_tty_matches(process, tty, generation))
		return 0;
	return 1;
}

/* Starts a new association generation, skipping zero. */
static void
tty_advance_association_locked(
	struct tty *tty)
{
	tty->association_generation++;
	if (tty->association_generation == 0)
		tty->association_generation = 1;
}

/* Makes a terminal the controlling terminal of a session leader. */
static int
tty_assign_controlling(
	struct tty *tty,
	struct process *process)
{
	struct tty *existing;
	uint64_t existing_generation;
	uint64_t generation;
	unsigned long irq;
	int claimed;
	int error;

	claimed = 0;

	/* Only a session leader may claim a terminal. */
	if (tty == NULL || process == NULL || process->session != process->pid)
		return EPERM;
	if (process_controlling_tty_snapshot(process, &existing,
	    &existing_generation) != 0)
		return EINVAL;

	/* A leader that already has a terminal may only reassert this one. */
	if (existing != NULL) {
		irq = spin_lock_irqsave(&tty->lock);
		generation = tty->association_generation;
		claimed = tty->session == process->session;
		spin_unlock_irqrestore(&tty->lock, irq);
		if (existing != tty)
			return EPERM;
		if (existing_generation != generation)
			return EPERM;
		if (!claimed)
			return EPERM;
		return 0;
	}

	/* Takes a free terminal, or one already held by this session. */
	irq = spin_lock_irqsave(&tty->lock);

	if (tty->session != 0 && tty->session != process->session) {
		spin_unlock_irqrestore(&tty->lock, irq);
		return EPERM;
	}

	if (tty->association_generation == 0)
		tty->association_generation = 1;
	claimed = tty->session == 0;
	tty->session = process->session;
	tty->foreground_pgrp = process->pgrp;
	generation = tty->association_generation;

	spin_unlock_irqrestore(&tty->lock, irq);

	/* Publishes the association on the process, undoing a lost race. */
	error = process_controlling_tty_attach(process, tty, generation);
	irq = spin_lock_irqsave(&tty->lock);

	if (tty->association_generation != generation ||
	    tty->session != process->session)
		error = EBUSY;
	if (error != 0 &&
	    claimed &&
	    tty->association_generation == generation &&
	    tty->session == process->session) {
		tty->session = 0;
		tty->foreground_pgrp = 0;
		tty_advance_association_locked(tty);
	}

	spin_unlock_irqrestore(&tty->lock, irq);

	if (error != 0)
		process_controlling_tty_detach_one(process, tty, generation);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Applies the job-control rules to a background process's terminal access. */
static int
tty_background(
	struct tty *tty,
	struct process *process,
	enum tty_background_operation operation)
{
	pid_t session;
	pid_t foreground;
	unsigned lflag;
	unsigned long irq;
	int decision;
	int signo;

	/* Only the controlling terminal applies job control. */
	if (!tty_process_controls(tty, process))
		return 0;

	/* Stops the process until it is in the foreground or must fail. */
	for (;;) {
		irq = spin_lock_irqsave(&tty->lock);
		session = tty->session;
		foreground = tty->foreground_pgrp;
		lflag = tty->termios.c_lflag;
		spin_unlock_irqrestore(&tty->lock, irq);
		if (process->session != session ||
		    process->pgrp == foreground ||
		    (operation == TTY_BACKGROUND_WRITE &&
		     (lflag & TOSTOP) == 0))
			return 0;
		if (operation == TTY_BACKGROUND_READ)
			signo = SIGTTIN;
		else
			signo = SIGTTOU;
		decision = signal_job_control_decision(thread_current(), signo);
		if (decision == EIO) {
			if (operation == TTY_BACKGROUND_READ)
				return EIO;
			return 0;
		}

		if (process_pgrp_is_orphaned(process))
			return EIO;
		if (decision != 0) {
			(void)process_signal_pgrp(process->session, process->pgrp,
			    signo);
			return decision;
		}

		/*
		 * The default action consumes the signal by stopping this
		 * process.  Other members of the group receive an ordinary
		 * generated signal; excluding self avoids leaving a duplicate
		 * pending stop after SIGCONT.
		 */
		(void)process_signal_pgrp_except(process->session, process->pgrp,
		    signo, process);
		process_stop_current(signo);

		/* SIGCONT does not necessarily foreground the group. */
	}
}

/* Waits until output is not flow-stopped, failing on hangup. */
static int
tty_wait_output_enabled(
	struct tty *tty,
	struct file *file)
{
	unsigned long irq;
	uint64_t sequence;
	int error;

	irq = spin_lock_irqsave(&tty->lock);

	/* Sleeps while stopped unless the file must not block. */
	while (tty->output_stopped && !tty->hungup) {
		if (file != NULL &&
		    (file_status_flags_get(file) & O_NONBLOCK) != 0) {
			spin_unlock_irqrestore(&tty->lock, irq);
			return EAGAIN;
		}

		sequence = waitq_sequence(&tty->write_waitq);
		error = waitq_sleep(&tty->write_waitq, &tty->lock, sequence, 0,
		    WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&tty->lock, irq);
			return error;
		}
	}

	if (tty->hungup) {
		spin_unlock_irqrestore(&tty->lock, irq);
		return EIO;
	}

	spin_unlock_irqrestore(&tty->lock, irq);

	return 0;
}

/*
 * Takes the oldest completed line, or as much of it as fits, off the queue.
 *
 * The caller holds the terminal lock and has seen a completed line.
 */
static size_t
tty_read_line_locked(
	struct tty *tty,
	uint8_t *output,
	size_t size)
{
	unsigned line_length;
	unsigned text_length;
	unsigned index;
	unsigned ends_line;
	unsigned ends_file;
	size_t count;
	size_t i;

	/*
	 * Finds where the oldest line ends: at the first byte marked as the
	 * end of a line, which the completed lines always contain.
	 */
	line_length = 0;
	ends_line = 0;
	while (!ends_line && line_length < tty->line_used) {
		index = tty_input_index(tty, line_length);
		ends_line = tty_input_mark(tty->input_ends_line, index);
		line_length++;
	}

	/*
	 * A line ended by VEOF reads as the bytes before the VEOF; one with
	 * none reads as end of file.  Any other line keeps its terminator.
	 */
	index = tty_input_index(tty, line_length - 1U);
	ends_file = tty_input_mark(tty->input_ends_file, index);
	text_length = line_length;
	if (ends_file)
		text_length--;

	/* Copies as much of the line as fits; the rest waits for the next read. */
	count = text_length;
	if (count > size)
		count = size;

	/* Takes those bytes off the queue into the reader's buffer. */
	for (i = 0; i < count; i++)
		output[i] = tty_input_take_locked(tty);

	/* Drops the VEOF once the bytes before it are read. */
	if (ends_file && count == text_length)
		(void)tty_input_take_locked(tty);

	/* Reports the bytes taken. */
	return count;
}

/*
 * Takes as many queued bytes as fit off the queue, as non-canonical input.
 *
 * The caller holds the terminal lock and is in non-canonical mode, so no
 * byte of the queue belongs to a line still being edited.
 */
static size_t
tty_read_queued_locked(
	struct tty *tty,
	uint8_t *output,
	size_t size)
{
	size_t count;
	size_t i;

	/* Copies what fits out of the ring. */
	count = tty->input_used;
	if (count > size)
		count = size;

	/* Takes those bytes off the queue into the reader's buffer. */
	for (i = 0; i < count; i++)
		output[i] = tty_input_take_locked(tty);

	/* Reports the bytes taken. */
	return count;
}

/* Starts the timer of the VMIN and VTIME a read now waits by. */
static int
tty_read_timer_start_locked(
	struct tty *tty,
	struct tty_read_timer *timer,
	unsigned minimum,
	unsigned deciseconds)
{
	uint64_t interval;
	int reusable;
	int error;

	/* Records the settings being timed; nothing has been timed under them yet. */
	reusable = (int)timer->deadline_reusable;
	timer->deadline_reusable = 0;
	timer->armed = 1;
	timer->minimum = minimum;
	timer->deciseconds = deciseconds;
	timer->timed_input_used = 0;
	timer->expired = 0;
	timer->deadline = 0;
	interval = kern_ms_to_ticks((uint64_t)deciseconds * 100U);

	/*
	 * A pure timer read (VMIN 0, VTIME above 0) runs its timer from now.
	 * The first timer of a call takes over the deadline a stop left
	 * behind, so a stopped and resumed read does not wait longer; a timer
	 * of settings that came in later starts afresh.
	 */
	if (deciseconds != 0 && minimum == 0) {
		if (reusable) {
			error = syscall_restart_deadline_after(interval, &timer->deadline);
		} else {
			error = syscall_restart_deadline_rearm(interval, &timer->deadline);
		}

		/* Reports a deadline that could not be computed. */
		if (error != 0)
			return error;

		/* Succeeded: the timer runs from now. */
		return 0;
	}

	/*
	 * An inter-byte timer (VMIN and VTIME both above 0) starts when input
	 * is seen.  A read resumed after a stop keeps the deadline it had for
	 * the bytes already queued.
	 */
	if (reusable &&
	    minimum != 0 &&
	    deciseconds != 0 &&
	    tty->input_used != 0 &&
	    curthread != NULL &&
	    curthread->syscall_stop_redispatch &&
	    curthread->syscall_wait_deadline_valid) {
		timer->deadline = curthread->syscall_wait_deadline;
		timer->timed_input_used = tty->input_used;
	}

	/* Succeeded: the timer is armed for the settings in force. */
	return 0;
}

/*
 * Decides whether a non-canonical read can finish by its VMIN and VTIME,
 * arming its timer on the first pass in non-canonical mode.
 *
 * The caller holds the terminal lock.  When the read cannot finish, the
 * timer's deadline is the one to sleep until.
 */
static int
tty_read_raw_ready_locked(
	struct tty *tty,
	struct tty_read_timer *timer,
	size_t size,
	int nonblocking,
	int *ready)
{
	unsigned minimum;
	unsigned deciseconds;
	uint64_t interval;
	int error;

	/* The read waits unless a rule below lets it finish. */
	*ready = 0;

	/*
	 * A read that has just found the terminal in non-canonical mode takes
	 * the VMIN and VTIME in force and keeps them while the mode lasts, as
	 * the BSD and Linux line disciplines keep them for a read already
	 * waiting: new values apply to the reads that come after.  A read
	 * never waits for more bytes than it can take, and a non-blocking one
	 * waits for none.
	 */
	if (!timer->armed) {
		minimum = tty->termios.c_cc[VMIN];
		deciseconds = tty->termios.c_cc[VTIME];
		if (minimum > size)
			minimum = (unsigned)size;
		if (nonblocking)
			minimum = 0;

		/* Starts the timer of those settings. */
		error = tty_read_timer_start_locked(tty, timer, minimum, deciseconds);
		if (error != 0)
			return error;
	}

	/* Decides by the settings the timer was armed for. */
	minimum = timer->minimum;
	deciseconds = timer->deciseconds;

	/* A timer that ran out ends the read with whatever is queued, even nothing. */
	if (timer->expired) {
		*ready = 1;
		return 0;
	}

	/*
	 * The minimum ends the read.  With no minimum, a read without VTIME
	 * ends at once, and one with VTIME waits for the first byte.
	 */
	if (tty->input_used >= minimum) {
		if (tty->input_used != 0 || deciseconds == 0) {
			*ready = 1;
			return 0;
		}
	}

	/*
	 * For MIN>0/TIME>0, TIME is an inter-byte timer.  Re-arm it
	 * whenever newly arrived input is observed, rather than
	 * measuring once from the first byte.
	 */
	interval = kern_ms_to_ticks((uint64_t)deciseconds * 100U);
	if (minimum != 0 &&
	    deciseconds != 0 &&
	    tty->input_used != 0 &&
	    tty->input_used != timer->timed_input_used) {
		error = syscall_restart_deadline_rearm(interval, &timer->deadline);
		if (error != 0)
			return error;

		/* Bytes up to here have restarted the timer; only later ones do again. */
		timer->timed_input_used = tty->input_used;
	}

	/* Succeeded: the read has to wait, until the timer's deadline if it has one. */
	return 0;
}

/*
 * Reads from a terminal by the rules of the mode it is in.
 *
 * ICANON is looked at afresh on every pass, under the same hold of the
 * lock that takes the bytes, so a read asleep when ICANON changes goes on
 * by the new mode: a canonical read stops waiting for a line once ICANON is
 * cleared, and a non-canonical read never takes bytes of a line still being
 * edited once ICANON is set.  Changing the settings wakes the readers so
 * that they look again.  VMIN and VTIME are taken when the read finds
 * itself in non-canonical mode and kept while it stays there; a canonical
 * read has no timer, since its zero would read as end of file.
 */
static ssize_t
tty_read(
	struct tty *tty,
	void *buffer,
	size_t size,
	int nonblocking)
{
	struct tty_read_timer timer;
	uint8_t *output;
	unsigned long irq;
	uint64_t deadline;
	uint64_t sequence;
	size_t count;
	int canonical;
	int ready;
	int error;

	/* Starts with no timer; the first non-canonical pass arms one. */
	output = buffer;
	timer.armed = 0;
	timer.deadline_reusable = 1;
	timer.minimum = 0;
	timer.deciseconds = 0;
	timer.timed_input_used = 0;
	timer.expired = 0;
	timer.deadline = 0;
	count = 0;

	/* Waits until the mode in force lets the read finish, then reads. */
	irq = spin_lock_irqsave(&tty->lock);

	for (;;) {
		/* Samples the mode once; this pass decides and takes by it. */
		canonical = 0;
		if ((tty->termios.c_lflag & ICANON) != 0)
			canonical = 1;

		/*
		 * Canonical mode finishes on a completed line and waits without
		 * a timer; a later return to non-canonical mode times afresh.
		 * Non-canonical mode finishes by VMIN and VTIME.
		 */
		if (canonical) {
			timer.armed = 0;
			deadline = 0;
			ready = 0;
			if (tty->line_used != 0)
				ready = 1;
		} else {
			error = tty_read_raw_ready_locked(tty, &timer, size, nonblocking, &ready);
			if (error != 0) {
				spin_unlock_irqrestore(&tty->lock, irq);
				return -error;
			}

			/* Sleeps no later than the timer of the settings in force. */
			deadline = timer.deadline;
		}

		/* Takes the line or the bytes the mode in force hands over. */
		if (ready) {
			if (canonical) {
				count = tty_read_line_locked(tty, output, size);
			} else {
				count = tty_read_queued_locked(tty, output, size);
			}

			break;
		}

		/* Hangup is end of file for a read that would wait. */
		if (tty->hungup) {
			spin_unlock_irqrestore(&tty->lock, irq);
			return 0;
		}

		/* A non-blocking read does not wait. */
		if (nonblocking) {
			spin_unlock_irqrestore(&tty->lock, irq);
			return -EAGAIN;
		}

		/*
		 * Sleeps until input arrives, the settings change or the timer
		 * runs out.  EAGAIN means a wakeup came while the sleep had the
		 * lock dropped to look for signals, and the loop looks again.
		 */
		sequence = waitq_sequence(&tty->read_waitq);
		error = waitq_sleep(&tty->read_waitq, &tty->lock, sequence,
		    deadline, WAITQ_INTERRUPTIBLE);
		if (error == ETIMEDOUT) {
			/* The next pass ends the read if the timer still applies. */
			timer.expired = 1;
		} else if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&tty->lock, irq);
			return -error;
		}
	}

	spin_unlock_irqrestore(&tty->lock, irq);

	/* Tells pollers that the queue has room again. */
	poll_notify();

	/* Lets a sender that IXOFF stopped go on, now that the queue has room. */
	tty_input_unthrottle(tty);

	/* Reports the bytes read. */
	return (ssize_t)count;
}

/* Tests that requested terminal settings are supported. */
/* Reports whether a speed is one of the ones with a name. */
static int
tty_speed_named(
	speed_t speed)
{
	static const speed_t named[] = {
		B0, B50, B75, B110, B134, B150, B200, B300, B600, B1200,
		B1800, B2400, B4800, B9600, B19200, B38400, B57600, B115200,
		B230400
	};
	unsigned index;

	/* Process each remaining element. */
	for (index = 0; index < sizeof(named) / sizeof(named[0]); index++)
		if (speed == named[index])
			return 1;

	/* Reports operation failure. */
	return 0;
}

static int
tty_termios_valid(
	const struct termios *value)
{
	/* Only eight-bit characters are supported. */
	if (value == NULL)
		return 0;
	if ((value->c_cflag & CS8) == 0)
		return 0;

	/*
	 * A terminal here has no wire, so a speed is a number carried from
	 * one end of a session to the other and nothing more.  The named
	 * ones are all accepted; a number that names none of them is not,
	 * so that a caller is told rather than quietly given something else.
	 */
	if (!tty_speed_named(value->c_ispeed) ||
	    !tty_speed_named(value->c_ospeed))
		return 0;
	return 1;
}

/* Handles a terminal control request for a console or pseudo terminal slave. */
static int
tty_ioctl_instance(
	struct tty *tty,
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	struct process *process;
	struct termios termios_value;
	struct winsize winsize_value;
	pid_t pid_value;
	pid_t session;
	pid_t pgrp;
	uint32_t index;
	unsigned long irq;
	int error;
	int flow_resumed;
	unsigned old_lflag;
	int changed;
	int queue;
	int action;
	uint8_t character;
	int duration;

	/* Names the calling process, if the request came from one. */
	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;
	error = 0;
	index = 0;
	(void)index;

	switch (request) {
	case TCGETS:
		/* Copies the settings out. */
		irq = spin_lock_irqsave(&tty->lock);
		termios_value = tty->termios;
		spin_unlock_irqrestore(&tty->lock, irq);
		error = copyout(&termios_value, argument, sizeof(termios_value));
		return error;
	case TCSETS:
	case TCSETSW:
	case TCSETSF:
		/* Installs new settings, draining or flushing as requested. */
		flow_resumed = 0;
		error = tty_background(tty, process, TTY_BACKGROUND_CONTROL);
		if (error != 0)
			return error;
		error = copyin(argument, &termios_value, sizeof(termios_value));
		if (error != 0)
			return error;
		if (!tty_termios_valid(&termios_value))
			return EINVAL;
		if (request != TCSETS) {
			error = tty_backend_drain(tty, file);
			if (error != 0)
				return error;
		}

		irq = spin_lock_irqsave(&tty->lock);
		if (request == TCSETSF)
			tty_flush_input_locked(tty);

		/* Turning IXON off releases a stop it caused. */
		if ((termios_value.c_iflag & IXON) == 0 &&
		    tty->output_stopped_by_ixon) {
			tty->output_stopped = 0;
			tty->output_stopped_by_ixon = 0;
			flow_resumed = 1;
		}

		old_lflag = tty->termios.c_lflag;
		tty->termios = termios_value;
		tty_switch_mode_locked(tty, old_lflag);
		waitq_wake_all(&tty->read_waitq);
		waitq_wake_all(&tty->write_waitq);
		spin_unlock_irqrestore(&tty->lock, irq);
		if (flow_resumed)
			tty_backend_set_flow(tty, 0);
		poll_notify();

		/* A flush or turning IXOFF off lets a sender that IXOFF stopped go on. */
		tty_input_unthrottle(tty);
		return 0;
	case TIOCGWINSZ:
		/* Copies the window size out. */
		irq = spin_lock_irqsave(&tty->lock);
		winsize_value = tty->winsize;
		spin_unlock_irqrestore(&tty->lock, irq);
		error = copyout(&winsize_value, argument, sizeof(winsize_value));
		return error;
	case TIOCSWINSZ:
		/* Installs a window size, telling the foreground group of a change. */
		error = copyin(argument, &winsize_value, sizeof(winsize_value));
		if (error != 0)
			return error;
		irq = spin_lock_irqsave(&tty->lock);
		changed = kern_memcmp(&tty->winsize, &winsize_value,
		    sizeof(winsize_value)) != 0;
		tty->winsize = winsize_value;
		session = tty->session;
		pgrp = tty->foreground_pgrp;
		spin_unlock_irqrestore(&tty->lock, irq);
#ifdef SIGWINCH
		if (changed && session > 0 && pgrp > 0)
			(void)process_signal_pgrp(session, pgrp, SIGWINCH);
#else
		(void)changed;
		(void)session;
		(void)pgrp;
#endif
		return 0;
	case TIOCGPGRP:
		/* Reports the foreground group to a controlled process. */
		if (!tty_process_controls(tty, process))
			return ENOTTY;
		irq = spin_lock_irqsave(&tty->lock);
		pid_value = tty->foreground_pgrp;
		spin_unlock_irqrestore(&tty->lock, irq);
		error = copyout(&pid_value, argument, sizeof(pid_value));
		return error;
	case TIOCGSID:
		/* Reports the session to a controlled process. */
		if (!tty_process_controls(tty, process))
			return ENOTTY;
		irq = spin_lock_irqsave(&tty->lock);
		pid_value = tty->session;
		spin_unlock_irqrestore(&tty->lock, irq);
		error = copyout(&pid_value, argument, sizeof(pid_value));
		return error;
	case TIOCSPGRP:
		/* Sets the foreground group to one of the session's groups. */
		if (!tty_process_controls(tty, process))
			return ENOTTY;
		error = tty_background(tty, process, TTY_BACKGROUND_CONTROL);
		if (error != 0)
			return error;
		error = copyin(argument, &pid_value, sizeof(pid_value));
		if (error != 0)
			return error;
		if (!process_pgrp_in_session(process->session, pid_value))
			return EPERM;
		irq = spin_lock_irqsave(&tty->lock);
		if (tty->session != process->session)
			error = EPERM;
		else
			tty->foreground_pgrp = pid_value;
		spin_unlock_irqrestore(&tty->lock, irq);
		poll_notify();
		return error;
	case TIOCSCTTY:
		error = tty_assign_controlling(tty, process);
		return error;
	case TIOCNOTTY:
		if (!tty_process_controls(tty, process))
			return ENOTTY;
		tty_detach_process(process);
		return 0;
	case TIOCFLUSH:
		/* Discards queued input, output, or both. */
		error = tty_background(tty, process, TTY_BACKGROUND_CONTROL);
		if (error != 0)
			return error;
		error = copyin(argument, &queue, sizeof(queue));
		if (error != 0)
			return error;
		if (queue != TCIFLUSH && queue != TCOFLUSH && queue != TCIOFLUSH)
			return EINVAL;
		if (queue != TCOFLUSH) {
			irq = spin_lock_irqsave(&tty->lock);
			tty_flush_input_locked(tty);
			spin_unlock_irqrestore(&tty->lock, irq);
			poll_notify();

			/* The queue is empty, so a sender that IXOFF stopped may go on. */
			tty_input_unthrottle(tty);
		}

		if (queue != TCIFLUSH) {
			error = tty_backend_flush_output(tty, file);
			if (error != 0)
				return error;
		}

		return 0;
	case TCXONC:
		/* Suspends or resumes output, or sends a flow character. */
		error = tty_background(tty, process, TTY_BACKGROUND_CONTROL);
		if (error != 0)
			return error;
		error = copyin(argument, &action, sizeof(action));
		if (error != 0)
			return error;
		if (action != TCOOFF &&
		    action != TCOON &&
		    action != TCIOFF &&
		    action != TCION)
			return EINVAL;
		if (action == TCOOFF || action == TCOON) {
			irq = spin_lock_irqsave(&tty->lock);
			if (tty->hungup) {
				error = EIO;
			} else {
				tty->output_stopped = action == TCOOFF;
				tty->output_stopped_by_ixon = 0;
				if (action == TCOON)
					waitq_wake_all(&tty->write_waitq);
			}

			spin_unlock_irqrestore(&tty->lock, irq);
			if (error == 0)
				tty_backend_set_flow(tty, action == TCOOFF);
			poll_notify();
			return error;
		}

		irq = spin_lock_irqsave(&tty->lock);
		if (action == TCIOFF)
			character = tty->termios.c_cc[VSTOP];
		else
			character = tty->termios.c_cc[VSTART];
		spin_unlock_irqrestore(&tty->lock, irq);
		if (character == TTY_VDISABLE)
			return 0;
		error = tty_backend_send_control(tty, file, character);
		return error;
	case TIOCDRAIN:
		error = tty_background(tty, process, TTY_BACKGROUND_CONTROL);
		if (error != 0)
			return error;
		error = tty_backend_drain(tty, file);
		return error;
	case TCSBRK:
		/* Drains the output; virtual terminals have no break line to assert. */
		error = tty_background(tty, process, TTY_BACKGROUND_CONTROL);
		if (error != 0)
			return error;
		error = copyin(argument, &duration, sizeof(duration));
		if (error != 0)
			return error;
		if (duration < 0)
			return EINVAL;
		error = tty_backend_drain(tty, file);
		if (error != 0)
			return error;
		return 0;
	default:
		return EOPNOTSUPP;
	}
}

/* Tests whether a handle still refers to its pair's current generation. */
static int
pty_handle_valid_locked(
	const struct pty_handle *handle)
{
	if (handle == NULL)
		return 0;
	if (!handle->pair->active)
		return 0;
	if (handle->generation != handle->pair->generation)
		return 0;
	return 1;
}

/* Queues slave output for the master, waiting for room unless nonblocking. */
static ssize_t
pty_output_bytes(
	struct pty_pair *pair,
	const uint8_t *bytes,
	size_t length,
	int nonblocking)
{
	size_t done;
	unsigned long irq;
	uint64_t sequence;
	int error;

	done = 0;
	irq = spin_lock_irqsave(&pair->lock);

	/* Fills the ring, sleeping for room while the master is open. */
	while (done < length) {
		if (nonblocking && done == 0 &&
		    PTY_OUTPUT_MAX - pair->output_used < length) {
			spin_unlock_irqrestore(&pair->lock, irq);
			return -EAGAIN;
		}
		while (done < length && pair->output_used < PTY_OUTPUT_MAX) {
			pair->output[pair->output_head] = bytes[done];
			done++;
			pair->output_head = (pair->output_head + 1U) % PTY_OUTPUT_MAX;
			pair->output_used++;
		}

		if (done != 0) {
			waitq_wake_all(&pair->output_waitq);
			poll_notify();
		}

		if (done == length)
			break;
		if (!pair->active || !pair->master_open) {
			spin_unlock_irqrestore(&pair->lock, irq);
			if (done != 0)
				return (ssize_t)done;
			return -EIO;
		}

		if (nonblocking) {
			spin_unlock_irqrestore(&pair->lock, irq);
			if (done != 0)
				return (ssize_t)done;
			return -EAGAIN;
		}

		/*
		 * Sleeps until the master makes room.  EAGAIN means a wakeup came
		 * while the sleep had the lock dropped to look for signals,
		 * and the loop looks again.
		 */
		sequence = waitq_sequence(&pair->output_waitq);
		error = waitq_sleep(&pair->output_waitq, &pair->lock,
		    sequence, 0, WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&pair->lock, irq);
			if (done != 0)
				return (ssize_t)done;
			return -error;
		}
	}

	spin_unlock_irqrestore(&pair->lock, irq);

	/* Reports the bytes queued. */
	return (ssize_t)done;
}

/* Finds the pseudo terminal pair a slave belongs to, or NULL for a console. */
static struct pty_pair *
tty_backend_pair(
	struct tty *tty)
{
	unsigned index;

	for (index = 0; index < PTY_MAX; index++) {
		if (&pty_pairs[index].slave == tty)
			return &pty_pairs[index];
	}

	return NULL;
}

/* Tells a pseudo terminal master whether slave output is flow-stopped. */
static void
tty_backend_set_flow(
	struct tty *tty,
	unsigned stopped)
{
	struct pty_pair *pair;
	unsigned long irq;

	/* A console has no master to tell. */
	pair = tty_backend_pair(tty);
	if (pair == NULL)
		return;
	irq = spin_lock_irqsave(&pair->lock);

	pair->slave_output_stopped = stopped != 0;
	waitq_wake_all(&pair->output_waitq);

	spin_unlock_irqrestore(&pair->lock, irq);
}

/* Waits until queued slave output has been read by the master. */
static int
tty_backend_drain(
	struct tty *tty,
	struct file *file)
{
	struct pty_pair *pair;
	unsigned long irq;
	uint64_t sequence;
	int error;

	pair = tty_backend_pair(tty);

	(void)file;

	/* Console writes reach the HAL synchronously and have no queued bytes. */
	if (pair == NULL)
		return 0;

	/* Sleeps while bytes remain and the master can still read them. */
	irq = spin_lock_irqsave(&pair->lock);

	while (pair->active && pair->master_open && pair->output_used != 0) {
		sequence = waitq_sequence(&pair->output_waitq);
		error = waitq_sleep(&pair->output_waitq, &pair->lock, sequence,
		    0, WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&pair->lock, irq);
			return error;
		}
	}

	if (!pair->active || !pair->master_open) {
		spin_unlock_irqrestore(&pair->lock, irq);
		return EIO;
	}

	spin_unlock_irqrestore(&pair->lock, irq);

	return 0;
}

/* Discards queued slave output. */
static int
tty_backend_flush_output(
	struct tty *tty,
	struct file *file)
{
	struct pty_pair *pair;
	unsigned long irq;

	pair = tty_backend_pair(tty);

	(void)file;

	/* A console has nothing queued. */
	if (pair == NULL)
		return 0;

	/* Empties the ring while the master is open. */
	irq = spin_lock_irqsave(&pair->lock);

	if (!pair->active || !pair->master_open) {
		spin_unlock_irqrestore(&pair->lock, irq);
		return EIO;
	}

	pair->output_head = 0;
	pair->output_tail = 0;
	pair->output_used = 0;
	waitq_wake_all(&pair->output_waitq);

	spin_unlock_irqrestore(&pair->lock, irq);

	poll_notify();
	return 0;
}

/* Sends a flow-control character to the master. */
static int
tty_backend_send_control(
	struct tty *tty,
	struct file *file,
	uint8_t byte)
{
	struct pty_pair *pair;
	ssize_t result;
	int nonblocking;

	/* A virtual console has no peer serial line to receive flow characters. */
	pair = tty_backend_pair(tty);
	if (pair == NULL)
		return 0;

	/* Queues the single byte. */
	nonblocking = 0;
	if (file != NULL && (file_status_flags_get(file) & O_NONBLOCK) != 0)
		nonblocking = 1;
	result = pty_output_bytes(pair, &byte, 1, nonblocking);
	if (result == 1)
		return 0;
	if (result < 0)
		return (int)-result;
	return EIO;
}

/*
 * Sends a flow-control character to the sender of the input without waiting.
 *
 * The input path may not sleep for room, so a pseudo terminal's master that
 * has none leaves the byte unsent, and the caller tries again with the next
 * byte or read.  A console has no line to send on yet.
 */
static int
tty_send_control_now(
	struct tty *tty,
	uint8_t byte)
{
	struct pty_pair *pair;
	ssize_t written;

	/* A virtual console has no peer line to receive a flow character. */
	pair = tty_backend_pair(tty);
	if (pair == NULL)
		return 0;

	/* Queues the single byte for the master, refusing to wait for room. */
	written = pty_output_bytes(pair, &byte, 1, 1);
	if (written != 1)
		return EAGAIN;

	/* Succeeded: the master has the byte. */
	return 0;
}

/*
 * Sends the VSTOP that IXOFF asked for while the lock was held.
 *
 * A VSTOP that could not be sent is forgotten, so the next byte received
 * asks for it again.
 */
static void
tty_input_deliver_stop(
	struct tty *tty,
	const struct tty_input_result *result)
{
	unsigned long irq;
	int error;

	/* Nothing to send when IXOFF did not ask. */
	if (!result->control_pending)
		return;

	/* Sends the character to the sender. */
	error = tty_send_control_now(tty, result->control_byte);
	if (error == 0)
		return;

	/* Forgets the stop that was not sent, so that the next byte asks again. */
	irq = spin_lock_irqsave(&tty->lock);

	tty->input_stopped_sent = 0;

	spin_unlock_irqrestore(&tty->lock, irq);
}

/*
 * Lets a sender go on when IXOFF has stopped it and the queue has room.
 *
 * It sends VSTART once the queue has drained to the low mark or IXOFF has
 * been turned off.  A VSTART that could not be sent is remembered as still
 * owed, so the next read tries again.
 */
static void
tty_input_unthrottle(
	struct tty *tty)
{
	unsigned long irq;
	unsigned owed;
	int error;
	uint8_t byte;

	/* Decides under the lock whether the sender has been stopped and may go on. */
	owed = 0;
	byte = TTY_VDISABLE;
	irq = spin_lock_irqsave(&tty->lock);

	if (tty->input_stopped_sent) {
		if (tty->input_used <= TTY_IXOFF_LOW || (tty->termios.c_iflag & IXOFF) == 0) {
			tty->input_stopped_sent = 0;
			byte = tty->termios.c_cc[VSTART];
			owed = 1;
		}
	}

	spin_unlock_irqrestore(&tty->lock, irq);

	/* Nothing to do while the sender is not stopped or the queue is still full. */
	if (!owed)
		return;

	/* A disabled VSTART cannot be sent. */
	if (byte == TTY_VDISABLE)
		return;

	/* Sends the character to the sender. */
	error = tty_send_control_now(tty, byte);
	if (error == 0)
		return;

	/* Remembers the VSTART still owed. */
	irq = spin_lock_irqsave(&tty->lock);

	tty->input_stopped_sent = 1;

	spin_unlock_irqrestore(&tty->lock, irq);
}

/* Feeds one byte from the master through the slave's line discipline. */
static void
pty_input_byte(
	struct pty_pair *pair,
	uint8_t byte)
{
	struct tty *tty;
	struct tty_input_result result;
	unsigned long irq;

	tty = &pair->slave;

	/* Runs the line discipline. */
	irq = spin_lock_irqsave(&tty->lock);

	tty_input_byte_locked(tty, byte, &result);

	spin_unlock_irqrestore(&tty->lock, irq);

	if (result.flow_changed)
		tty_backend_set_flow(tty, result.output_stopped);
	if (result.notify)
		poll_notify();

	/* Echoes back to the master under the output flags. */
	(void)tty_output_send(tty, NULL, result.echo, result.echo_length, 1);

	/* Asks the sender to stop when IXOFF found the queue filling up. */
	tty_input_deliver_stop(tty, &result);

	/* A signal character may have flushed the queue, which lets a stopped sender go on. */
	if (result.signal_number != 0)
		tty_input_unthrottle(tty);

	/* Delivers a signal character's signal. */
	if (result.signal_number != 0 &&
	    result.signal_session > 0 &&
	    result.signal_pgrp > 0)
		(void)process_signal_pgrp(result.signal_session,
		    result.signal_pgrp, result.signal_number);
}

/* Opens the multiplexer, allocating a fresh pseudo terminal pair. */
static int
pty_master_open(
	struct file *file)
{
	struct pty_handle *handle;
	struct pty_pair *pair;
	struct ucred *credential;
	pid_t old_session;
	uint64_t old_association_generation;
	uid_t owner_uid;
	unsigned i;
	unsigned long irq;

	pair = NULL;

	/*
	 * The slave belongs to the real user of whoever opens the master
	 * (grantpt, BUG-098, ws035-p120), so that a person's program -- a terminal of the
	 * desktop -- can open the terminal it asked for.  Its group stays 0:
	 * with mode 0620 the group may write to the terminal, and the
	 * caller's own group would let its other members do that (Linux
	 * devpts uses the group tty, which this system does not have).  A
	 * login server running as root hands its terminal on with chown as
	 * before.
	 */
	owner_uid = 0;
	credential = cred_current_ref();
	if (credential != NULL) {
		owner_uid = credential->ruid;
		cred_release(credential);
	}

	/* Allocates the handle and claims a free pair. */
	handle = kern_malloc(sizeof(*handle));
	if (handle == NULL)
		return ENFILE;
	irq = spin_lock_irqsave(&pty_registry_lock);

	for (i = 0; i < PTY_MAX; i++) {
		if (!pty_pairs[i].active) {
			pair = &pty_pairs[i];
			pair->active = 1;
			pair->locked = 1;
			pair->master_open = 1;
			pair->slave_opens = 0;
			pair->slave_ever_opened = 0;
			pair->output_head = 0;
			pair->output_tail = 0;
			pair->output_used = 0;
			pair->slave_output_stopped = 0;

			/* A fresh pair belongs to the user who opened it, in the group 0. */
			pair->owner_uid = owner_uid;
			pair->owner_gid = 0;
			pair->owner_mode = 0620U;
			pair->generation++;
			if (pair->generation == 0)
				pair->generation = 1;
			break;
		}
	}

	spin_unlock_irqrestore(&pty_registry_lock, irq);

	if (pair == NULL) {
		kern_free(handle);
		return ENOSPC;
	}

	/* Resets the slave, detaching any session of its previous life. */
	irq = spin_lock_irqsave(&pair->slave.lock);

	old_session = pair->slave.session;
	old_association_generation = pair->slave.association_generation;
	tty_advance_association_locked(&pair->slave);
	tty_flush_input_locked(&pair->slave);
	tty_default_termios(&pair->slave.termios);

	/*
	 * No size until the master's owner gives one (TIOCSWINSZ), as on other
	 * systems: a program reading 0 columns uses COLUMNS or its own default,
	 * not the console's size or a size left by the pair's previous life
	 * (BUG-242).
	 */
	kern_memset(&pair->slave.winsize, 0, sizeof(pair->slave.winsize));
	pair->slave.session = 0;
	pair->slave.foreground_pgrp = 0;
	pair->slave.hungup = 0;
	pair->slave.output_stopped = 0;
	pair->slave.output_stopped_by_ixon = 0;
	pair->slave.literal_next = 0;
	pair->slave.output_column = 0;
	pair->slave.input_stopped_sent = 0;

	spin_unlock_irqrestore(&pair->slave.lock, irq);

	if (old_session > 0)
		process_controlling_tty_detach_session(old_session, &pair->slave,
		    old_association_generation);

	/* Binds the file to the master side. */
	handle->pair = pair;
	handle->generation = pair->generation;
	handle->master = 1;
	file->f_data = handle;
	file->f_ops = &pty_master_file_ops;
	return 0;
}

/* Closes the master, hanging up the slave and its session. */
static int
pty_master_close(
	struct file *file)
{
	struct pty_handle *handle;
	struct pty_pair *pair;
	unsigned deactivate;
	unsigned long irq;
	pid_t session;
	pid_t pgrp;
	uint64_t association_generation;

	handle = file->f_data;
	deactivate = 0;
	session = 0;
	pgrp = 0;
	association_generation = 0;

	/* Ignores a file that never bound a pair. */
	if (handle == NULL)
		return 0;

	/* Marks the master closed; the pair dies with the last slave. */
	pair = handle->pair;
	irq = spin_lock_irqsave(&pair->lock);

	if (pty_handle_valid_locked(handle)) {
		pair->master_open = 0;
		deactivate = pair->slave_opens == 0;
		waitq_wake_all(&pair->output_waitq);
	}

	spin_unlock_irqrestore(&pair->lock, irq);

	/* Hangs up the slave and releases its session. */
	irq = spin_lock_irqsave(&pair->slave.lock);

	pair->slave.hungup = 1;
	pair->slave.output_stopped = 0;
	pair->slave.output_stopped_by_ixon = 0;
	session = pair->slave.session;
	pgrp = pair->slave.foreground_pgrp;
	association_generation = pair->slave.association_generation;
	if (session > 0) {
		pair->slave.session = 0;
		pair->slave.foreground_pgrp = 0;
		tty_advance_association_locked(&pair->slave);
	}

	waitq_wake_all(&pair->slave.read_waitq);
	waitq_wake_all(&pair->slave.write_waitq);

	spin_unlock_irqrestore(&pair->slave.lock, irq);

	if (session > 0)
		process_controlling_tty_detach_session(session, &pair->slave,
		    association_generation);
	if (session > 0 && pgrp > 0) {
		(void)process_signal_pgrp(session, pgrp, SIGHUP);
		(void)process_signal_pgrp(session, pgrp, SIGCONT);
	}

	/* Frees the pair when no slave remains. */
	if (deactivate) {
		irq = spin_lock_irqsave(&pty_registry_lock);
		pair->active = 0;
		spin_unlock_irqrestore(&pty_registry_lock, irq);
	}

	kern_free(handle);
	file->f_data = NULL;
	poll_notify();
	return 0;
}

/* Reads slave output from the master side. */
static ssize_t
pty_master_read(
	struct file *file,
	void *buffer,
	size_t size)
{
	struct pty_handle *handle;
	struct pty_pair *pair;
	uint8_t *output;
	unsigned long irq;
	size_t count;
	size_t i;
	uint64_t sequence;
	int error;

	handle = file->f_data;
	output = buffer;

	/* Rejects an unbound file or a missing buffer. */
	if (handle == NULL || buffer == NULL)
		return -EINVAL;
	if (size == 0)
		return 0;

	/* Waits for output while the slave is open and not flow-stopped. */
	pair = handle->pair;
	irq = spin_lock_irqsave(&pair->lock);

	while (pty_handle_valid_locked(handle) &&
	    (pair->output_used == 0 || pair->slave_output_stopped) &&
	    (!pair->slave_ever_opened || pair->slave_opens != 0)) {
		if ((file_status_flags_get(file) & O_NONBLOCK) != 0) {
			spin_unlock_irqrestore(&pair->lock, irq);
			return -EAGAIN;
		}

		/*
		 * Sleeps until the slave writes.  EAGAIN means a wakeup came
		 * while the sleep had the lock dropped to look for signals,
		 * and the loop looks again.
		 */
		sequence = waitq_sequence(&pair->output_waitq);
		error = waitq_sleep(&pair->output_waitq, &pair->lock, sequence, 0,
		    WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&pair->lock, irq);
			return -error;
		}
	}

	if (!pty_handle_valid_locked(handle)) {
		spin_unlock_irqrestore(&pair->lock, irq);
		return -EIO;
	}

	if (pair->output_used == 0) {
		spin_unlock_irqrestore(&pair->lock, irq);
		return 0;
	}

	/* Copies what fits out of the ring. */
	if (pair->output_used < size)
		count = pair->output_used;
	else
		count = size;
	for (i = 0; i < count; i++) {
		output[i] = pair->output[pair->output_tail];
		pair->output_tail = (pair->output_tail + 1U) % PTY_OUTPUT_MAX;
		pair->output_used--;
	}

	waitq_wake_all(&pair->output_waitq);

	spin_unlock_irqrestore(&pair->lock, irq);

	poll_notify();

	/* Reports the bytes read. */
	return (ssize_t)count;
}

/* Writes master input into the slave's line discipline. */
static ssize_t
pty_master_write(
	struct file *file,
	const void *buffer,
	size_t size)
{
	struct pty_handle *handle;
	const uint8_t *input;
	struct pty_pair *pair;
	unsigned long irq;
	size_t i;

	handle = file->f_data;
	input = buffer;

	/* Rejects an unbound file or a missing buffer. */
	if (handle == NULL || buffer == NULL)
		return -EINVAL;

	/* The slave must still be there to receive. */
	pair = handle->pair;
	irq = spin_lock_irqsave(&pair->lock);

	if (!pty_handle_valid_locked(handle) ||
	    !pair->master_open ||
	    (pair->slave_ever_opened && pair->slave_opens == 0)) {
		spin_unlock_irqrestore(&pair->lock, irq);
		return -EIO;
	}

	spin_unlock_irqrestore(&pair->lock, irq);

	/* Feeds each byte through the line discipline. */
	for (i = 0; i < size; i++)
		pty_input_byte(pair, input[i]);
	return (ssize_t)size;
}

/* Handles the master-only controls, forwarding the rest to the slave. */
static int
pty_master_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	struct pty_handle *handle;
	struct pty_pair *pair;
	unsigned long irq;
	int error;
	uint32_t number;
	int32_t locked;

	handle = file->f_data;
	error = 0;

	/* Rejects an unbound file. */
	if (handle == NULL)
		return EINVAL;
	pair = handle->pair;
	switch (request) {
	case TIOCGPTN:
		/* Reports the slave's number. */
		number = pair->index;
		error = copyout(&number, argument, sizeof(number));
		return error;
	case TIOCSPTLCK:
		/* Locks or unlocks the slave against opening. */
		error = copyin(argument, &locked, sizeof(locked));
		if (error != 0)
			return error;
		irq = spin_lock_irqsave(&pair->lock);
		if (!pty_handle_valid_locked(handle))
			error = EIO;
		else
			pair->locked = locked != 0;
		spin_unlock_irqrestore(&pair->lock, irq);
		return error;
	default:
		error = tty_ioctl_instance(&pair->slave, file, request, argument);
		return error;
	}
}

/* Reports the readiness of the master side. */
static int
pty_master_poll(
	struct file *file,
	short events,
	short *revents)
{
	struct pty_handle *handle;
	struct pty_pair *pair;
	short result;
	unsigned long irq;

	handle = file->f_data;
	result = 0;

	/* Rejects an unbound file or a missing result. */
	if (handle == NULL || revents == NULL)
		return EINVAL;

	/* Readable with slave output; writable while a slave can read. */
	pair = handle->pair;
	irq = spin_lock_irqsave(&pair->lock);

	if (!pty_handle_valid_locked(handle)) {
		result = POLLERR | POLLHUP;
	} else {
		if (pair->output_used != 0 &&
		    (!pair->slave_output_stopped || pair->slave_opens == 0))
			result |= events & (POLLIN | POLLRDNORM);
		if (pair->master_open &&
		    (!pair->slave_ever_opened || pair->slave_opens != 0))
			result |= events & (POLLOUT | POLLWRNORM);
		if (pair->slave_ever_opened && pair->slave_opens == 0)
			result |= POLLHUP;
	}

	spin_unlock_irqrestore(&pair->lock, irq);

	*revents = result;
	return 0;
}

/* Opens a slave, making it the controlling terminal of a session leader. */
static int
pty_slave_open(
	struct file *file)
{
	uintptr_t encoded;
	struct pty_handle *handle;
	struct pty_pair *pair;
	struct process *process;
	unsigned index;
	unsigned long irq;

	/* The device node encodes the pair index plus one. */
	encoded = (uintptr_t)file->f_inode->i_data;
	if (encoded == 0)
		return ENXIO;
	index = (unsigned)(encoded - 1U);
	if (index >= PTY_MAX)
		return ENXIO;
	handle = kern_malloc(sizeof(*handle));
	if (handle == NULL)
		return ENFILE;

	/* The pair must be live with its master open and unlocked. */
	pair = &pty_pairs[index];
	irq = spin_lock_irqsave(&pair->lock);

	if (!pair->active || !pair->master_open || pair->locked) {
		spin_unlock_irqrestore(&pair->lock, irq);
		kern_free(handle);
		if (pair->locked)
			return EACCES;
		return ENXIO;
	}

	pair->slave_opens++;
	pair->slave_ever_opened = 1;
	handle->pair = pair;
	handle->generation = pair->generation;
	handle->master = 0;

	spin_unlock_irqrestore(&pair->lock, irq);

	file->f_data = handle;

	/* A session leader without O_NOCTTY takes the slave as its terminal. */
	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;
	if (process != NULL &&
	    (file_status_flags_get(file) & O_NOCTTY) == 0 &&
	    process->session == process->pid)
		(void)tty_assign_controlling(&pair->slave, process);
	poll_notify();
	return 0;
}

/* Closes a slave, freeing the pair when the master is gone too. */
static int
pty_slave_close(
	struct file *file)
{
	struct pty_handle *handle;
	struct pty_pair *pair;
	unsigned deactivate;
	unsigned long irq;

	handle = file->f_data;
	deactivate = 0;

	/* Ignores a file that never bound a pair. */
	if (handle == NULL)
		return 0;

	/* The last slave close wakes the master and may free the pair. */
	pair = handle->pair;
	irq = spin_lock_irqsave(&pair->lock);

	if (pty_handle_valid_locked(handle) && pair->slave_opens != 0) {
		pair->slave_opens--;
		if (pair->slave_opens == 0) {
			waitq_wake_all(&pair->output_waitq);
			deactivate = !pair->master_open;
		}
	}

	spin_unlock_irqrestore(&pair->lock, irq);

	if (deactivate) {
		irq = spin_lock_irqsave(&pty_registry_lock);
		pair->active = 0;
		spin_unlock_irqrestore(&pty_registry_lock, irq);
	}

	kern_free(handle);
	file->f_data = NULL;
	poll_notify();
	return 0;
}

/* Reads from a slave, subject to job control. */
static ssize_t
pty_slave_read(
	struct file *file,
	void *buffer,
	size_t size)
{
	struct pty_handle *handle;
	struct tty *tty;
	struct process *process;
	int error;
	int nonblocking;
	ssize_t result;

	handle = file->f_data;
	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;

	/* Rejects an unbound file. */
	if (handle == NULL)
		return -EIO;

	/* A background process is stopped or refused first. */
	tty = &handle->pair->slave;
	error = tty_background(tty, process, TTY_BACKGROUND_READ);
	if (error != 0)
		return -error;

	/* Reads by the rules of the mode the terminal is in while the read lasts. */
	nonblocking = (file_status_flags_get(file) & O_NONBLOCK) != 0;
	result = tty_read(tty, buffer, size, nonblocking);
	return result;
}

/* Writes to a slave, subject to job control and flow control. */
static ssize_t
pty_slave_write(
	struct file *file,
	const void *buffer,
	size_t size)
{
	struct pty_handle *handle;
	struct pty_pair *pair;
	struct tty *tty;
	struct process *process;
	unsigned long irq;
	int error;

	/* Names the calling process, if the write came from one. */
	handle = file->f_data;
	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;

	/* Rejects an unbound file or a missing buffer. */
	if (handle == NULL || buffer == NULL)
		return -EINVAL;

	/* The master must be open to receive. */
	pair = handle->pair;
	irq = spin_lock_irqsave(&pair->lock);

	if (!pty_handle_valid_locked(handle) || !pair->master_open) {
		spin_unlock_irqrestore(&pair->lock, irq);
		return -EIO;
	}

	spin_unlock_irqrestore(&pair->lock, irq);

	/* A background process is stopped or refused, then flow control applies. */
	tty = &pair->slave;
	error = tty_background(tty, process, TTY_BACKGROUND_WRITE);
	if (error != 0)
		return -error;
	error = tty_wait_output_enabled(tty, file);
	if (error != 0)
		return -error;

	/* Reports the bytes the other end accepted. */
	return tty_backend_write(tty, file, buffer, size);
}

/* Handles a terminal control request on a slave. */
static int
pty_slave_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	struct pty_handle *handle;
	int error;

	handle = file->f_data;
	if (handle == NULL)
		return EIO;

	/* Reports the failure. */
	error = tty_ioctl_instance(&handle->pair->slave, file, request, argument);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the readiness of a slave. */
static int
pty_slave_poll(
	struct file *file,
	short events,
	short *revents)
{
	struct pty_handle *handle;
	struct pty_pair *pair;
	struct tty *tty;
	short result;
	unsigned output_stopped;
	unsigned long irq;
	int readable;

	handle = file->f_data;
	result = 0;

	/* Rejects an unbound file or a missing result. */
	if (handle == NULL || revents == NULL)
		return EINVAL;

	/* Readable with input; writable while the master is open and not stopped. */
	pair = handle->pair;
	tty = &pair->slave;
	irq = spin_lock_irqsave(&tty->lock);

	if ((tty->termios.c_lflag & ICANON) != 0)
		readable = tty->line_used != 0;
	else
		readable = tty->input_used != 0;
	if (readable)
		result |= events & (POLLIN | POLLRDNORM);
	output_stopped = tty->output_stopped;

	spin_unlock_irqrestore(&tty->lock, irq);

	irq = spin_lock_irqsave(&pair->lock);

	if (pair->master_open) {
		if (!output_stopped)
			result |= events & (POLLOUT | POLLWRNORM);
	} else {
		result |= POLLHUP;
	}

	spin_unlock_irqrestore(&pair->lock, irq);

	*revents = result;
	return 0;
}

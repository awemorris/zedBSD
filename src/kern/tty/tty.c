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
#include "kern/file-async.h"
#include "kern/cdev.h"
#include "kern/kmem.h"
#include "kern/input-keymap.h"
#include "kern/klog.h"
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
#include "tty-column.h"
#include "tty-csi.h"
#include "tty-input.h"
#include "tty-line.h"
#include "tty-output.h"
#include "tty-port-logic.h"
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
 * The device numbers of the terminals.  The virtual terminals are numbered
 * from the value console-device.c registers ttyv0 with, and a pseudo
 * terminal slave from the value devfs.c gives /dev/pts/N; both must agree
 * with those.
 */
#define TTY_VT_DEVICE_BASE 0x00010010U
#define TTY_PTS_DEVICE_BASE 0x00020000U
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
 * characters, rubbing out echoes three for each column taken back, and
 * reprinting the line echoes up to two for each byte of the line; the echo of
 * a line too long for this is cut short (the line itself is kept whole).
 */
#define TTY_ECHO_MAX (256U * 6U + 4U)

/*
 * The most columns that are rubbed out of the screen.  Rubbing out a column
 * echoes three characters, so this is what the echo's room, less its reserve,
 * takes.  A longer erasure starts a new screen line: the kill character as
 * ECHOK would, and the others by showing what is left of the line again.
 */
#define TTY_ECHO_RUBOUT_MAX ((TTY_ECHO_MAX - 4U) / 3U)

/*
 * The longest the last close of a serial port waits for the output it holds
 * to be taken by its driver, in milliseconds.  A driver that never takes it
 * (output stopped by a flow-control character that never goes on) must not
 * hold the close for ever.
 */
#define TTY_PORT_CLOSE_DRAIN_MS 2000U

/*
 * The port's input admission is worked out for the most queue places one
 * received byte can take; the line discipline's own count of the most
 * places one byte takes must be the same number, or a byte admitted could
 * still be dropped for want of room.
 */
_Static_assert(TTY_PORT_INPUT_COST_MAX == TTY_INPUT_BYTES_MAX,
    "the port's input admission and the line discipline disagree on the cost of one byte");
#define TTY_VDISABLE ((cc_t)0xffU)

/*
 * UNIX98-style pseudo terminals.  The slave uses the same termios and
 * background-process checks as the physical console; only its byte
 * transport is different.
 */
#define PTY_MAX TTY_PTY_MAX
#define PTY_OUTPUT_MAX 4096U

/*
 * The most bytes queued for a pseudo terminal's master at once.  It is a
 * multiple of the three bytes that rub out a column, so that the wiping of
 * a line longer than a run is cut between columns.
 */
#define TTY_PTY_RUN_MAX 240U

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
	struct tty_column output_column;

	/*
	 * The column the echo of the line being edited began in, and whether
	 * the screen still shows that echo from there on.  The columns an
	 * erasure takes back are counted from it.  A line that is not shown so
	 * (a program wrote into it, say) is shown again when it is next
	 * edited.  Both are set when the first byte of a line is typed.
	 */
	struct tty_column line_column;
	unsigned line_shown;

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
 * The serial line the console's terminals are shown on, when a platform
 * has registered one.
 *
 * The four virtual terminals share the one line, as they share the one
 * cable.  The line's driver registers once; until then ops is NULL and
 * the terminals only remember their control modes.  The spinlock guards
 * the fields that change after registration and never nests inside a
 * terminal's lock; the mutex lets one driver operation run at a time and
 * is taken with no spinlock held, from process context only.
 */
struct tty_line {
	/* Guards the fields below that change after the line is registered. */
	struct spinlock lock;

	/* Lets one driver operation run at a time. */
	struct mutex mutex;

	/* The driver's operations; published last, with release order, and read with acquire order. */
	const struct tty_line_ops *ops;

	/* The driver's own pointer, handed back on every operation; written before ops is published. */
	void *line;

	/* The settings the hardware has, as the driver last reported them. */
	struct tty_line_settings actual;

	/* The control modes CREAD, HUPCL and CLOCAL, which the line keeps for every terminal. */
	unsigned soft_cflag;

	/* Nonzero while a speed of B0 holds the modem lines down. */
	unsigned hungup;

	/* Nonzero while the last close dropped the modem lines for HUPCL. */
	unsigned dropped_by_close;

	/* How many opens of the console and its terminals are outstanding. */
	unsigned opens;

	/* Nonzero when only the superuser or a console's controlling terminal may change the line. */
	unsigned restricted;

	/* The lowest speed the line takes, in bits per second. */
	uint32_t baud_min;

	/* The highest speed the line takes, in bits per second. */
	uint32_t baud_max;

	/* Nonzero when the line can do hardware flow control; otherwise its flow is always none. */
	unsigned flow_capable;
};

static struct tty_line console_line;

/*
 * Where a serial port's slot is in its life.  Only the registry's lock
 * changes it, and it is read with acquire order elsewhere.
 *
 * FREE: no node, no open file; the slot may be taken.  RESERVED: a
 * registration has taken the slot and is making its node.  LIVE: the node
 * is there and the driver answers.  WITHDRAWN: the driver is gone (no
 * operation of it runs or will be called) and the node is still there.
 * RELEASED: the node is gone and files that were open are still open; the
 * last close makes the slot FREE.
 */
enum tty_port_state {
	TTY_PORT_FREE,
	TTY_PORT_RESERVED,
	TTY_PORT_LIVE,
	TTY_PORT_WITHDRAWN,
	TTY_PORT_RELEASED
};

/*
 * A serial port made a terminal.
 *
 * Allocated when its slot is first used and never freed, since a process
 * may keep the terminal as its controlling terminal; a later registration
 * of the same number makes the same memory a terminal again.  The locks
 * and queues are set up once and not set up again, as nobody sleeps on a
 * free slot.
 */
struct tty_port {
	/* The terminal. */
	struct tty tty;

	/* The line the terminal's settings go to; its lock and mutex are set up once. */
	struct tty_line line;

	/* Guards the fields below that change after the registration; never nests with tty.lock or line.lock. */
	struct spinlock lock;

	/* Writers wait here for room in the ring, drains for an empty ring. */
	struct wait_queue output_waitq;

	/* Opens wait here for the carrier. */
	struct wait_queue open_waitq;

	/* The output written and not yet taken by the driver. */
	struct tty_port_ring ring;

	/* The driver's operations; NULL once withdrawn. */
	const struct tty_port_ops *ops;

	/* The driver's pointer, handed back on every operation. */
	void *port;

	/* What the driver said the port is; its strings point into the arrays below. */
	struct tty_port_description description;
	char driver[16];
	char detail[48];

	/* The node's registration, held from the registration to the release. */
	struct cdev *node;

	/* The N of ttyU<N>. */
	unsigned index;

	/* Advanced at every registration; an open file carries the one it was opened under. */
	unsigned generation;

	/* Where the slot is in its life. */
	enum tty_port_state state;

	/* The open files of this registration (and of a withdrawn one until they close). */
	unsigned opens;

	/* Nonzero from the driver's open succeeding until its close. */
	unsigned opened;

	/* The driver's operations that never sleep and are running now. */
	unsigned calls;

	/* The TTY_MODEM_OUTPUTS bits last given to the driver. */
	unsigned modem_out;

	/* The TTY_MODEM_INPUTS bits last reported. */
	unsigned modem_in;

	/* Nonzero while input was refused and the driver is owed an input_room call; changed atomically. */
	unsigned room_wanted;

	/* Nonzero after the carrier fell with CLOCAL clear, until the last file closes. */
	unsigned carrier_hungup;
};

/* What an open file of a port keeps: the port and the registration it was opened under. */
struct tty_port_handle {
	struct tty_port *tp;
	unsigned generation;
};

/*
 * How many graphical owners (GPU display leases) hold the keyboard away from
 * the console; the keyboard reaches the console at zero.
 * Changed and read atomically.
 */
static unsigned console_input_holds;
static struct spinlock console_output_lock;
static unsigned active_vt;

/*
 * Lets one thread at a time show output; taken before console_output_lock.
 * A serial console takes about 0.1 ms for a character, so a thread draws
 * with interrupts on, which a spinlock would not allow.
 */
static struct mutex console_show_mutex;

/*
 * How many bytes at the end of the active console's history are not drawn
 * yet.  Not zero means that the holder of console_show_mutex is drawing
 * them and will draw what is added after them.  console_output_lock
 * protects it.
 */
static size_t console_unshown;

/*
 * The escape-sequence reader of each virtual console.
 *
 * A sequence may arrive split across writes, so its parameters wait here.
 * console_output_lock serializes every use, except that a nonzero
 * console_unshown leaves it to the thread that draws; a console that
 * redraws from its history resets its reader first.
 */
static struct tty_csi_parser console_escape[TTY_VT_COUNT];

/*
 * The graphic rendition each virtual console writes text with.
 *
 * It starts as plain text (the zero value is not plain, so a console
 * starts it in tty_console_init) and changes only through a
 * select-graphic-rendition command.  It is protected as console_escape is.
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
 * screen is blanked.  It is protected as console_escape is.
 */
static unsigned console_attribute_marked[TTY_VT_COUNT];

static char vt_history[TTY_VT_COUNT][TTY_VT_HISTORY];
static size_t vt_history_used[TTY_VT_COUNT];

/*
 * How many bytes at the end of each virtual console's history the console's
 * serial line does not have yet.
 *
 * Output of a console that is not shown waits here for the console to be
 * shown.  When the history is drawn again, only these bytes go out on the
 * line, so the terminal at its other end reads each byte once.  The count
 * may pass the history's length when old bytes were dropped.
 * console_output_lock protects it.
 */
static size_t vt_history_unsent[TTY_VT_COUNT];
static struct spinlock pty_registry_lock;
static struct pty_pair pty_pairs[PTY_MAX];

/*
 * The serial ports, by number.  A slot's memory is allocated on its first
 * use and kept; a slot is taken or given back only under the registry's
 * lock, which may be held while a port's lock is taken, never the reverse.
 */
static struct tty_port *tty_ports[TTY_PORT_MAX];
static struct spinlock tty_port_registry_lock;

static void tty_flush_input_locked(struct tty *tty);
static void tty_default_termios(struct termios *termios);
static unsigned tty_console_rows(void);
static unsigned tty_console_columns(void);
static void tty_console_csi(unsigned vt);
static void tty_console_text(unsigned vt, const char *bytes, unsigned length);
static void tty_console_attributed_byte(char byte, uint8_t attribute);
static int tty_render_is_text(unsigned char byte);
static void tty_render_control(unsigned vt, unsigned char byte);
static void tty_render(unsigned vt, const char *bytes, size_t length, int to_line);
static void tty_echo(struct tty *tty, const char *bytes, size_t length, int echo);
static void tty_show_pending(void);
static unsigned tty_input_index(const struct tty *tty, unsigned offset);
static unsigned tty_input_mark(const uint8_t *marks, unsigned index);
static void tty_input_set_mark(uint8_t *marks, unsigned index, unsigned marked);
static void tty_input_append_locked(struct tty *tty, uint8_t byte);
static uint8_t tty_input_take_locked(struct tty *tty);
static uint8_t tty_edit_last(const struct tty *tty);
static void tty_edit_remove_last_locked(struct tty *tty);
static void tty_end_line_locked(struct tty *tty, unsigned ends_file);
static int tty_cc_matches(const struct tty *tty, unsigned index, uint8_t byte);
static void tty_echo_append(struct tty_input_result *result, uint8_t byte);
static unsigned tty_echo_form(const struct tty *tty, uint8_t byte, uint8_t *form);
static void tty_echo_character(const struct tty *tty, struct tty_input_result *result, uint8_t byte);
static void tty_echo_rub_out(struct tty_input_result *result, unsigned columns);
static void tty_echo_queue_full(const struct tty *tty, struct tty_input_result *result);
static enum tty_edit_action tty_canonical_action(const struct tty *tty, uint8_t byte);
static unsigned tty_edit_column(const struct tty *tty);
static void tty_edit_remove_character_locked(struct tty *tty);
static void tty_edit_reprint_locked(struct tty *tty, struct tty_input_result *result);
static void tty_edit_show_taken_back_locked(struct tty *tty, struct tty_input_result *result, unsigned before);
static void tty_erase_word_locked(struct tty *tty, struct tty_input_result *result);
static void tty_kill_line_locked(struct tty *tty, struct tty_input_result *result);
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
static int tty_termios_valid(const struct termios *value, const struct termios *current);
static int tty_ioctl_instance(struct tty *tty, struct file *file, unsigned long request, uintptr_t argument);
static ssize_t tty_instance_read(struct tty *tty, struct file *file, void *buffer, size_t size);
static ssize_t tty_instance_write(struct tty *tty, struct file *file, const void *buffer, size_t size);
static int tty_instance_poll(struct tty *tty, struct file *file, short events, short *revents);
static ssize_t tty_backend_write(struct tty *tty, struct file *file, const void *buffer, size_t size);
static ssize_t tty_output_send(struct tty *tty, struct file *file, const uint8_t *bytes, size_t size, int echo);
static int tty_output_nonblocking(struct file *file);
static int tty_output_sleep(struct tty *tty, unsigned milliseconds);
static void tty_output_snapshot(struct tty *tty, unsigned *oflag, struct tty_column *column);
static void tty_output_set_column(struct tty *tty, unsigned oflag, const struct tty_column *column, int echo);
static ssize_t tty_output_console(struct tty *tty, struct file *file, const uint8_t *bytes, size_t size, int echo);
static ssize_t tty_output_pty(struct tty *tty, struct pty_pair *pair, struct file *file, const uint8_t *bytes, size_t size, int echo);
static int tty_send_control_now(struct tty *tty, uint8_t byte);
static void tty_input_unthrottle(struct tty *tty);
static void tty_input_deliver_stop(struct tty *tty, const struct tty_input_result *result);
static void tty_ixoff_check_locked(struct tty *tty, struct tty_input_result *result);
static struct tty *tty_controlling(void);
static int tty_is_console(const struct tty *tty);
static const struct pty_pair * tty_slave_pair(const struct tty *tty);
static struct tty_line * tty_line_of(struct tty *tty);
static const struct tty_line_ops * tty_line_ops_get(struct tty_line *line);
static int tty_line_permitted(struct tty_line *line);
static void tty_line_snapshot(struct tty_line *line, struct tty_line_settings *settings, unsigned *soft_cflag, unsigned *hungup);
static void tty_line_get_termios(struct tty *tty, struct termios *value);
static int tty_line_prepare(struct tty *tty, const struct termios *value, struct tty_line_request *request);
static void tty_line_apply(struct tty *tty, const struct tty_line_request *request);
static void tty_line_drain(struct tty *tty);
static void tty_line_break(struct tty *tty, int duration);
static void tty_line_send_control(struct tty *tty, uint8_t byte);
static void tty_input_feed(struct tty *tty, uint8_t byte, enum tty_line_error error);
static void tty_input_literal_locked(struct tty *tty, const uint8_t *bytes, unsigned count, struct tty_input_result *result);
static int pty_handle_valid_locked(const struct pty_handle *handle);
static ssize_t pty_output_bytes(struct pty_pair *pair, const uint8_t *bytes, size_t length, int nonblocking);
static struct pty_pair * tty_backend_pair(struct tty *tty);
static void tty_backend_set_flow(struct tty *tty, unsigned stopped);
static int tty_backend_drain(struct tty *tty, struct file *file);
static int tty_backend_flush_output(struct tty *tty, struct file *file);
static int tty_backend_send_control(struct tty *tty, struct file *file, uint8_t byte);
static void pty_input_byte(struct pty_pair *pair, uint8_t byte);
static struct tty_port * tty_backend_port(const struct tty *tty);
static ssize_t tty_output_port(struct tty *tty, struct tty_port *tp, struct file *file, const uint8_t *bytes, size_t size, int echo);
static const struct tty_port_ops * tty_port_call_begin(struct tty_port *tp, void **port);
static void tty_port_call_end(struct tty_port *tp);
static void tty_port_output_ready(struct tty_port *tp);
static void tty_port_send_control(struct tty_port *tp, uint8_t byte);
static void tty_port_input_room(struct tty_port *tp);
static void tty_backend_input_room(struct tty *tty);
static ssize_t tty_port_output_bytes(struct tty_port *tp, const uint8_t *bytes, size_t length, int nonblocking, int *unkicked);
static int tty_port_drain_ring(struct tty_port *tp);
static void tty_port_wait_ring_empty(struct tty_port *tp, unsigned milliseconds);
static int tty_port_flush_ring(struct tty_port *tp);
static int tty_port_hardware_closed(struct tty *tty);
static enum tty_port_input_action tty_port_input_decide(struct tty *tty);
static enum tty_port_state tty_port_state_get(const struct tty_port *tp);
static void tty_port_state_set_locked(struct tty_port *tp, enum tty_port_state state);
static struct tty_port * tty_port_allocate(void);
static void tty_port_copy_text(char *target, size_t capacity, const char *source);
static void tty_port_prepare(struct tty_port *tp, const struct tty_port_ops *ops, void *port, const struct tty_port_description *description);
static int tty_port_reserve(struct tty_port **result);
static void tty_port_quiet_locked(struct tty *tty);
static void tty_port_reset_terminal(struct tty_port *tp);
static void tty_port_opens_drop(struct tty_port *tp);
static int tty_port_handle_live(const struct tty_port_handle *handle);
static int tty_port_first_open(struct tty_port *tp);
static void tty_port_last_close(struct tty_port *tp);
static int tty_port_open(struct file *file);
static int tty_port_close(struct file *file);
static ssize_t tty_port_read(struct file *file, void *buffer, size_t size);
static ssize_t tty_port_write(struct file *file, const void *buffer, size_t size);
static int tty_port_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int tty_port_poll(struct file *file, short events, short *revents);
static const void *tty_port_async_key(struct file *file);
static void tty_hangup(struct tty *tty);
static void tty_port_hangup(struct tty_port *tp);
static int tty_port_open_wait(struct tty_port *tp, const struct tty_port_handle *handle, int nonblocking);
static void tty_port_line_get(void *line, struct tty_line_settings *actual);
static unsigned tty_port_line_set(void *line, const struct tty_line_settings *wanted, unsigned items, struct tty_line_settings *actual);
static void tty_port_line_modem(void *line, int assert);
static void tty_port_line_send_break(void *line, unsigned milliseconds);
static int tty_port_line_drain(void *line);
static void tty_port_line_send_control(void *line, uint8_t byte);
static const struct tty_port_ops * tty_port_line_driver(struct tty_port *tp, void **port);
static int pty_master_open(struct file *file);
static int pty_master_close(struct file *file);
static ssize_t pty_master_read(struct file *file, void *buffer, size_t size);
static ssize_t pty_master_write(struct file *file, const void *buffer, size_t size);
static int pty_master_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int pty_master_poll(struct file *file, short events, short *revents);
static const void *pty_master_async_key(struct file *file);
static int pty_slave_open(struct file *file);
static int pty_slave_close(struct file *file);
static ssize_t pty_slave_read(struct file *file, void *buffer, size_t size);
static ssize_t pty_slave_write(struct file *file, const void *buffer, size_t size);
static int pty_slave_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int pty_slave_poll(struct file *file, short events, short *revents);
static const void *pty_slave_async_key(struct file *file);

static const struct file_ops pty_master_file_ops = {
	.read = pty_master_read,
	.write = pty_master_write,
	.ioctl = pty_master_ioctl,
	.poll = pty_master_poll,
	.async_key = pty_master_async_key,
	.close = pty_master_close,
};

static const struct cdev_ops pty_ptmx_ops = {
	.open = pty_master_open,
};

/* The operations of every serial port's node. */
static const struct cdev_ops tty_port_cdev_ops = {
	.open = tty_port_open,
	.close = tty_port_close,
	.read = tty_port_read,
	.write = tty_port_write,
	.ioctl = tty_port_ioctl,
	.poll = tty_port_poll,
	.async_key = tty_port_async_key,
};

/* The line operations of every serial port's terminal: they pass on to the port's driver. */
static const struct tty_line_ops tty_port_line_ops = {
	.get = tty_port_line_get,
	.set = tty_port_line_set,
	.modem = tty_port_line_modem,
	.send_break = tty_port_line_send_break,
	.drain = tty_port_line_drain,
	.send_control = tty_port_line_send_control,
};

const struct file_ops tty_pty_slave_file_ops = {
	.open = pty_slave_open,
	.read = pty_slave_read,
	.write = pty_slave_write,
	.ioctl = pty_slave_ioctl,
	.poll = pty_slave_poll,
	.async_key = pty_slave_async_key,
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
	kern_memset(vt_history_unsent, 0, sizeof(vt_history_unsent));
	active_vt = 0;
	console_unshown = 0;
	spin_init(&console_output_lock, LOCK_RANK_TTY, "console output");
	(void)mutex_init(&console_show_mutex, LOCK_RANK_DEVICE, "console show");
	spin_init(&tty_port_registry_lock, LOCK_RANK_TTY, "tty port registry");

	/* Starts the console's line with no driver; the terminals keep CREAD and CLOCAL. */
	kern_memset(&console_line, 0, sizeof(console_line));
	spin_init(&console_line.lock, LOCK_RANK_TTY, "console line");
	(void)mutex_init(&console_line.mutex, LOCK_RANK_DEVICE, "console line");
	console_line.soft_cflag = CREAD | CLOCAL;
	console_line.restricted = 1;
	console_line.baud_min = TTY_LINE_BAUD_MIN;
	console_line.baud_max = UINT32_MAX;
	console_line.flow_capable = 0;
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
 *
 * It may sleep, waiting for the output that is being shown.
 */
int
tty_vt_activate(
	unsigned vt)
{
	unsigned long irq;
	int line_only;

	/* Rejects an unknown console. */
	if (vt >= TTY_VT_COUNT)
		return EINVAL;

	/* Waits for the output being shown on the console that leaves the screen. */
	mutex_lock(&console_show_mutex);

	/* Clears the screen and leaves the console's whole history to be drawn. */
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
	console_unshown = vt_history_used[vt];

	/*
	 * A serial line that is the whole console has no screen to draw the
	 * history on, so the terminal at its other end is given all of it
	 * again.  Writing no bytes only asks which kind the console is.
	 */
	line_only = kern_text_line_write(vt_history[vt], 0);
	if (line_only)
		vt_history_unsent[vt] = vt_history_used[vt];

	spin_unlock_irqrestore(&console_output_lock, irq);

	/* Draws the console's history and shows its cursor. */
	tty_show_pending();
	kern_text_update_cursor();
	mutex_unlock(&console_show_mutex);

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
		if (accepted) {
			poll_notify();
			file_async_notify(tty);
		}
		return;
	}

	/*
	 * Maps the key to a byte, applying the control modifier.  Backspace
	 * is DEL, the terminal's erase character; with control it is BS.
	 */
	if (key == INPUT_KEY_ENTER)
		byte = '\n';
	else if (key == INPUT_KEY_BACKSPACE)
		byte = (event & INPUT_KEY_CTRL) != 0 ? 8 : 127;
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
	/* A keyboard or a serial line without an error report: plain data. */
	tty_input_feed(&console_ttys[active_vt], byte, TTY_LINE_ERROR_NONE);
}

/*
 * Feeds one byte the console's serial line received, with its error.
 *
 * Without a registered line this is the plain input of a byte.  With one,
 * a line whose receiver is switched off (CREAD clear) drops the byte.
 */
void
tty_console_input_byte_status(
	uint8_t byte,
	enum tty_line_error error)
{
	const struct tty_line_ops *ops;
	unsigned long irq;
	unsigned soft_cflag;

	/* Without a line there is no CREAD to obey and no error to read. */
	ops = tty_line_ops_get(&console_line);
	if (ops == NULL) {
		tty_console_input_byte(byte);
		return;
	}

	/* Reads whether the line's receiver is on. */
	irq = spin_lock_irqsave(&console_line.lock);

	soft_cflag = console_line.soft_cflag;

	spin_unlock_irqrestore(&console_line.lock, irq);

	/* Drops the byte of a receiver that CREAD switched off (XBD 11.2.4). */
	if ((soft_cflag & CREAD) == 0)
		return;

	/* Feeds the byte with the error the line reported for it. */
	tty_input_feed(&console_ttys[active_vt], byte, error);
}

/*
 * Runs one received byte through a terminal's line discipline.
 *
 * The error decides what becomes of the byte: ordinary input, a drop, a
 * literal run of bytes, or an interrupt.  A console's caller names the
 * active terminal, as only the active terminal is shown; a serial port's
 * caller names the port's terminal.
 */
static void
tty_input_feed(
	struct tty *tty,
	uint8_t byte,
	enum tty_line_error error)
{
	struct tty_input_result result;
	enum tty_input_action action;
	unsigned long irq;
	unsigned count;
	uint8_t bytes[TTY_INPUT_BYTES_MAX];

	/* Decides under the lock what the byte becomes, and runs it through the terminal. */
	irq = spin_lock_irqsave(&tty->lock);

	count = 0;
	action = tty_input_error_bytes(tty->termios.c_iflag, byte, error, bytes, &count);
	if (action == TTY_INPUT_ACTION_DROP) {
		spin_unlock_irqrestore(&tty->lock, irq);
		return;
	}

	/* Takes the byte as the error decided: queued as is, an interrupt, or ordinary input. */
	if (action == TTY_INPUT_ACTION_LITERAL) {
		tty_input_literal_locked(tty, bytes, count, &result);
	} else if (action == TTY_INPUT_ACTION_INTERRUPT) {
		/* A break flushes the input and interrupts the foreground group. */
		kern_memset(&result, 0, sizeof(result));
		tty_flush_input_locked(tty);
		result.signal_number = SIGINT;
		result.signal_session = tty->session;
		result.signal_pgrp = tty->foreground_pgrp;
		result.notify = 1;
		result.output_flags = tty->termios.c_oflag;
		result.output_stopped = tty->output_stopped;
	} else {
		tty_input_byte_locked(tty, byte, &result);
	}

	/* An echo that stopped output drops leaves the line not shown as typed. */
	if (result.output_stopped && result.echo_length != 0)
		tty->line_shown = 0;

	spin_unlock_irqrestore(&tty->lock, irq);

	/*
	 * Tells the end that carries the output when a flow-control character
	 * stopped or released it.  A console has no end to tell.
	 */
	if (result.flow_changed)
		tty_backend_set_flow(tty, result.output_stopped);

	if (result.notify) {
		poll_notify();
		file_async_notify(tty);
	}

	/* Shows the echo under the output flags unless output is stopped. */
	if (!result.output_stopped)
		(void)tty_output_send(tty, NULL, result.echo, result.echo_length, 1);

	/* Asks the sender to stop when IXOFF found the queue filling up. */
	tty_input_deliver_stop(tty, &result);

	/* A break also discards the output not yet sent (XBD 11.2.2). */
	if (action == TTY_INPUT_ACTION_INTERRUPT)
		(void)tty_backend_flush_output(tty, NULL);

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
	int closed;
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

	/* A serial port whose hardware is closed has no input to give: end of file. */
	closed = tty_port_hardware_closed(tty);
	if (closed != 0)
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
	int closed;

	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;

	/* Rejects a missing terminal. */
	if (tty == NULL)
		return -EINVAL;

	/* A serial port whose hardware is closed has nobody to send to: output would only pile up. */
	closed = tty_port_hardware_closed(tty);
	if (closed != 0)
		return -EIO;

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
 * holds the other end; a serial port holds it for its driver.  Writing to
 * the controlling terminal has to reach the right one of those, and a
 * console's renderer ignores the others, so the choice cannot be left to
 * it.  Either way the output flags are applied first.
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
	struct tty_port *tp;
	ssize_t written;

	/* A console takes the whole run and cannot refuse it; a pseudo terminal and a serial port can. */
	pair = tty_backend_pair(tty);
	tp = NULL;
	if (pair == NULL)
		tp = tty_backend_port(tty);
	if (pair != NULL) {
		written = tty_output_pty(tty, pair, file, bytes, size, echo);
	} else if (tp != NULL) {
		written = tty_output_port(tty, tp, file, bytes, size, echo);
	} else {
		written = tty_output_console(tty, file, bytes, size, echo);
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
	struct tty_column *column)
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
	const struct tty_column *column,
	int echo)
{
	unsigned long irq;

	/* Records what was sent under the lock that the flags are read under. */
	irq = spin_lock_irqsave(&tty->lock);

	/* A program's output moves the line away from where it was echoed. */
	if (!echo)
		tty->line_shown = 0;

	/* Without OPOST the column is not kept, so there is nothing to record. */
	if ((oflag & OPOST) != 0)
		tty->output_column = *column;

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
	struct tty_column column;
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
			tty_echo(tty, (const char *)pending, pending_used, echo);
			pending_used = 0;
		}

		/* Gathers the bytes this byte is sent as. */
		kern_memcpy(pending + pending_used, step.bytes, step.length);
		pending_used += step.length;

		/* Records the column the cursor is left in. */
		tty_output_set_column(tty, oflag, &column, echo);

		/* An echo and a file that must not sleep do not wait out a delay. */
		if (echo || step.delay_milliseconds == 0)
			continue;

		/* A file that must not sleep does not wait either; its flags may have changed. */
		nonblocking = tty_output_nonblocking(file);
		if (nonblocking)
			continue;

		/* Shows what was sent so far, then waits out the delay. */
		tty_echo(tty, (const char *)pending, pending_used, echo);
		pending_used = 0;
		error = tty_output_sleep(tty, step.delay_milliseconds);
		if (error != 0) {
			/* Interrupted: this byte was sent, and the rest of the write is not. */
			done++;
			return (ssize_t)done;
		}
	}

	/* Shows the last run. */
	tty_echo(tty, (const char *)pending, pending_used, echo);

	/* Reports the bytes written. */
	return (ssize_t)size;
}

/*
 * Queues a run of bytes for the master of a pseudo terminal under the
 * slave's output flags.
 *
 * The bytes are gathered and queued a run at a time, so that the master
 * reads a short output (the backspace, blank and backspace that rub out a
 * character) whole.  A write's run is no longer than the room there is, so
 * a full queue cuts a write only between the bytes it was given, never a
 * carriage return from its newline.  An echo waits until its whole run has
 * room, as a part of it would show a half-made erasure.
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
	uint8_t run[TTY_PTY_RUN_MAX];
	size_t run_used;
	size_t limit;
	size_t taken;
	size_t done;
	unsigned oflag;
	struct tty_column column;
	struct tty_column next_column;
	unsigned delay;
	int nonblocking;
	int error;
	ssize_t written;

	/* Queues what the bytes are sent as, one run at a time. */
	done = 0;
	while (done < size) {
		nonblocking = tty_output_nonblocking(file);

		/* A write's run is what the queue seems to have room for; the queue looks again under its lock. */
		limit = PTY_OUTPUT_MAX - __atomic_load_n(&pair->output_used, __ATOMIC_RELAXED);
		if (echo || limit > sizeof(run))
			limit = sizeof(run);

		/* Gathers the run against the flags and the column it starts with; its first byte is taken even without room. */
		tty_output_snapshot(tty, &oflag, &column);
		run_used = 0;
		delay = 0;
		for (taken = 0; done + taken < size && delay == 0; taken++) {
			next_column = column;
			tty_output_process(oflag, &next_column, bytes[done + taken], &step);
			if (taken != 0 && run_used + step.length > limit)
				break;

			/* The byte joins the run, and the column moves with it. */
			kern_memcpy(run + run_used, step.bytes, step.length);
			run_used += step.length;
			column = next_column;

			/* A delay ends the run, but an echo and a file that must not sleep do not wait it out. */
			if (!echo && !nonblocking)
				delay = step.delay_milliseconds;
		}

		/* Queues the run; a byte that is dropped (a carriage return at column 0 under ONOCR) leaves none to queue. */
		if (run_used != 0) {
			written = pty_output_bytes(pair, run, run_used, nonblocking);

			/* Nothing of the run was queued: reports what was written before, or why not. */
			if (written < 0) {
				if (done != 0)
					return (ssize_t)done;
				return written;
			}
		}

		/* The run is on its way, so the column moves with it. */
		tty_output_set_column(tty, oflag, &column, echo);
		done += taken;
		if (delay == 0)
			continue;

		/* Waits out the delay; a signal ends the write with what was sent. */
		error = tty_output_sleep(tty, delay);
		if (error != 0)
			return (ssize_t)done;
	}

	/* Reports the bytes written. */
	return (ssize_t)done;
}

/*
 * Queues a run of bytes for a serial port's driver under the terminal's
 * output flags.
 *
 * What one byte becomes is queued as a unit, so that a newline and its
 * carriage return are not split by a full ring.  A write waits for room
 * in the ring.  An echo and a file that must not sleep do not wait: the
 * input path that sends an echo runs on the driver's own thread, and if
 * that thread waited for the driver to take output, nothing would ever
 * take it.  An echo that does not fit is dropped; a write that must not
 * sleep takes what fits and is told to try again for the rest.
 */
static ssize_t
tty_output_port(
	struct tty *tty,
	struct tty_port *tp,
	struct file *file,
	const uint8_t *bytes,
	size_t size,
	int echo)
{
	struct tty_output_step step;
	size_t done;
	unsigned oflag;
	struct tty_column column;
	int nonblocking;
	int unkicked;
	int error;
	ssize_t written;

	/* Queues the bytes each byte is sent as, one byte at a time. */
	done = 0;
	unkicked = 0;
	while (done < size) {
		/* An echo never waits for room, whatever the file would do. */
		nonblocking = tty_output_nonblocking(file);
		if (echo)
			nonblocking = 1;

		/* Reads the flags and the column the byte is processed against. */
		tty_output_snapshot(tty, &oflag, &column);
		tty_output_process(oflag, &column, bytes[done], &step);

		/* A byte that is dropped (a carriage return at column 0 under ONOCR) queues nothing. */
		if (step.length != 0) {
			written = tty_port_output_bytes(tp, step.bytes, step.length, nonblocking, &unkicked);

			/* Nothing was queued: reports what was written before, or why not. */
			if (written <= 0) {
				if (unkicked)
					tty_port_output_ready(tp);
				if (done != 0)
					return (ssize_t)done;
				if (echo)
					return 0;
				if (written < 0)
					return written;
				return -EAGAIN;
			}
		}

		/* The byte is on its way, so the column moves with it. */
		tty_output_set_column(tty, oflag, &column, echo);
		done++;

		/* An echo and a file that must not sleep do not wait out a delay. */
		if (echo || step.delay_milliseconds == 0)
			continue;

		/* A file that must not sleep does not wait either; its flags may have changed. */
		nonblocking = tty_output_nonblocking(file);
		if (nonblocking)
			continue;

		/* Tells the driver what is queued before the wait, so the delay is between bytes on the wire. */
		if (unkicked) {
			tty_port_output_ready(tp);
			unkicked = 0;
		}

		/* Waits out the delay; a signal ends the write with what was sent. */
		error = tty_output_sleep(tty, step.delay_milliseconds);
		if (error != 0)
			break;
	}

	/* Tells the driver that bytes are waiting for it. */
	if (unkicked)
		tty_port_output_ready(tp);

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
 * Names the console terminal an O_ASYNC owner follows: the terminal the input
 * paths name when they queue a byte.
 */
const void *
tty_vt_async_key(
	unsigned vt)
{
	/* A console that does not exist cannot be followed. */
	if (vt >= TTY_VT_COUNT)
		return NULL;

	/* Reports the terminal. */
	return &console_ttys[vt];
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
	struct tty_port *tp;
	short result;
	unsigned long irq;
	unsigned ring_room;
	unsigned gone;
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
	gone = tty->hungup;

	spin_unlock_irqrestore(&tty->lock, irq);

	/*
	 * A serial port is writable only while its ring has room, and is hung
	 * up once its driver is gone.  The port's lock is taken after the
	 * terminal's is given up.
	 */
	tp = tty_backend_port(tty);
	if (tp != NULL) {
		irq = spin_lock_irqsave(&tp->lock);

		ring_room = tty_port_ring_room(&tp->ring);
		if (tp->ops == NULL)
			gone = 1;

		spin_unlock_irqrestore(&tp->lock, irq);

		/* A full ring takes no write until the driver has taken some. */
		if (ring_room == 0U)
			result &= ~(POLLOUT | POLLWRNORM);

		/* A port that was hung up or taken from its driver reports the hangup. */
		if (gone != 0U)
			result |= POLLHUP;
	}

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
	error = cdev_register("ptmx", 0x0001000aU, &pty_ptmx_ops, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads where a port's slot is in its life. */
static enum tty_port_state
tty_port_state_get(
	const struct tty_port *tp)
{
	enum tty_port_state state;

	/* Reads with acquire order, so what the registration wrote before it went live is seen. */
	state = __atomic_load_n(&tp->state, __ATOMIC_ACQUIRE);

	/* Reports where the slot is. */
	return state;
}

/* Moves a port's slot to another state; the registry's lock is held. */
static void
tty_port_state_set_locked(
	struct tty_port *tp,
	enum tty_port_state state)
{
	/* Writes with release order, so the fields written before are seen by whoever sees the state. */
	__atomic_store_n(&tp->state, state, __ATOMIC_RELEASE);
}

/* Allocates the memory of a slot and sets up what is set up once: its locks, queues and ring. */
static struct tty_port *
tty_port_allocate(void)
{
	struct tty_port *tp;
	int error;

	/* Allocates the slot's memory, zeroed, so that the slot starts free. */
	tp = kern_calloc(1U, sizeof(*tp));
	if (tp == NULL)
		return NULL;

	/* Sets up the terminal's lock and queues. */
	spin_init(&tp->tty.lock, LOCK_RANK_TTY, "serial port tty");
	waitq_init(&tp->tty.read_waitq, "serial port input");
	waitq_init(&tp->tty.write_waitq, "serial port output flow");
	tp->tty.association_generation = 1;

	/* Sets up the line's lock and the mutex that lets one driver operation run at a time. */
	spin_init(&tp->line.lock, LOCK_RANK_TTY, "serial port line");
	error = mutex_init(&tp->line.mutex, LOCK_RANK_DEVICE, "serial port line");
	if (error != 0) {
		kern_free(tp);
		return NULL;
	}

	/* Sets up the port's own lock, queues and ring. */
	spin_init(&tp->lock, LOCK_RANK_TTY, "serial port");
	waitq_init(&tp->output_waitq, "serial port output room");
	waitq_init(&tp->open_waitq, "serial port carrier");
	tty_port_ring_init(&tp->ring);
	tp->state = TTY_PORT_FREE;

	/* Succeeded: the memory of a free slot. */
	return tp;
}

/* Copies a string into an array, cut to fit; a NULL source gives an empty string. */
static void
tty_port_copy_text(
	char *target,
	size_t capacity,
	const char *source)
{
	size_t i;

	i = 0;

	/* Copies the characters that fit, leaving room for the end of the string. */
	if (source != NULL) {
		while (i + 1U < capacity && source[i] != '\0') {
			target[i] = source[i];
			i++;
		}
	}

	/* Ends the string. */
	target[i] = '\0';
}

/*
 * Makes a terminal's state quiet: no input, no hangup, no stopped output.
 *
 * The terminal's lock is held.  The settings (termios, window size) and
 * the controlling session are not touched.
 */
static void
tty_port_quiet_locked(
	struct tty *tty)
{
	/* Drops the queued input, the hangup, the stopped output and the column. */
	tty_flush_input_locked(tty);
	tty->hungup = 0;
	tty->output_stopped = 0;
	tty->output_stopped_by_ixon = 0;
	kern_memset(&tty->output_column, 0, sizeof(tty->output_column));
	tty->input_stopped_sent = 0;
}

/*
 * Gives a terminal the settings of a fresh port.
 *
 * The settings are the defaults of a pseudo terminal with HUPCL, and no
 * session controls the terminal.  The association generation goes on from
 * where it was and is never set back to zero: a process that kept the
 * terminal from an earlier registration must find its reference stale, so
 * the generation also moves on when a session still held the terminal.
 */
static void
tty_port_reset_terminal(
	struct tty_port *tp)
{
	struct tty *tty;
	unsigned long irq;

	tty = &tp->tty;

	/* Starts the terminal from its defaults. */
	irq = spin_lock_irqsave(&tty->lock);

	tty_default_termios(&tty->termios);
	tty->termios.c_cflag |= HUPCL;
	kern_memset(&tty->winsize, 0, sizeof(tty->winsize));

	/* A session that still held the terminal loses it: the generation moves on, skipping zero. */
	if (tty->session != 0)
		tty_advance_association_locked(tty);
	tty->session = 0;
	tty->foreground_pgrp = 0;
	tty_port_quiet_locked(tty);

	spin_unlock_irqrestore(&tty->lock, irq);
}

/*
 * Sets a reserved slot up for a new registration.
 *
 * Nobody else uses a slot that is reserved, so the fields are written
 * under their own locks only to keep each field's rule.
 */
static void
tty_port_prepare(
	struct tty_port *tp,
	const struct tty_port_ops *ops,
	void *port,
	const struct tty_port_description *description)
{
	unsigned long irq;

	/* Starts the terminal from its defaults. */
	tty_port_reset_terminal(tp);

	/* Gives the line 9600 baud, 8 bits, no parity, 1 stop bit, no flow control, and no adapter yet. */
	irq = spin_lock_irqsave(&tp->line.lock);

	__atomic_store_n(&tp->line.ops, NULL, __ATOMIC_RELEASE);
	tp->line.line = tp;
	tp->line.actual.char_bits = 8;
	tp->line.actual.stop_bits = 1;
	tp->line.actual.parity = TTY_LINE_PARITY_NONE;
	tp->line.actual.baud = 9600;
	tp->line.actual.flow = TTY_LINE_FLOW_NONE;
	tp->line.soft_cflag = CREAD | CLOCAL | HUPCL;
	tp->line.hungup = 0;
	tp->line.dropped_by_close = 0;
	tp->line.opens = 0;
	tp->line.restricted = 0;
	tp->line.baud_min = description->baud_min;
	tp->line.baud_max = description->baud_max;
	tp->line.flow_capable = (description->capabilities & TTY_PORT_CAN_RTSCTS) != 0U;

	spin_unlock_irqrestore(&tp->line.lock, irq);

	/* Records the driver, what the port is, and an empty port with nothing open. */
	irq = spin_lock_irqsave(&tp->lock);

	tty_port_ring_clear(&tp->ring);
	tp->ops = ops;
	tp->port = port;
	tty_port_copy_text(tp->driver, sizeof(tp->driver), description->driver);
	tty_port_copy_text(tp->detail, sizeof(tp->detail), description->detail);
	tp->description.driver = tp->driver;
	tp->description.detail = NULL;
	if (description->detail != NULL)
		tp->description.detail = tp->detail;
	tp->description.baud_min = description->baud_min;
	tp->description.baud_max = description->baud_max;
	tp->description.capabilities = description->capabilities;
	tp->node = NULL;
	tp->opens = 0;
	tp->opened = 0;
	tp->calls = 0;
	tp->modem_out = 0;
	tp->modem_in = 0;
	tp->carrier_hungup = 0;
	__atomic_store_n(&tp->room_wanted, 0U, __ATOMIC_RELEASE);

	spin_unlock_irqrestore(&tp->lock, irq);

	/*
	 * Starts a new registration of the slot.  A file opened under an
	 * earlier one carries the earlier generation and so finds its port
	 * gone.
	 */
	__atomic_add_fetch(&tp->generation, 1U, __ATOMIC_RELEASE);
}

/*
 * Reserves the lowest free slot.
 *
 * The slot is marked reserved under the registry's lock, so two
 * registrations at once never take the same one.  A slot never used has no
 * memory yet; it is made with no lock held (it may sleep) and the search
 * starts again, as another slot may have come free meanwhile.
 */
static int
tty_port_reserve(
	struct tty_port **result)
{
	struct tty_port *tp;
	struct tty_port *spare;
	struct tty_port *candidate;
	enum tty_port_state state;
	unsigned long irq;
	unsigned index;
	unsigned slot;
	unsigned found;

	spare = NULL;

	/* Looks for the lowest free slot until one is reserved or none is left. */
	for (;;) {
		irq = spin_lock_irqsave(&tty_port_registry_lock);

		/* A slot is free when it has no memory yet or is in the state FREE. */
		found = 0;
		tp = NULL;
		slot = 0;
		for (index = 0; index < TTY_PORT_MAX; index++) {
			candidate = tty_ports[index];
			state = TTY_PORT_FREE;
			if (candidate != NULL)
				state = tty_port_state_get(candidate);
			if (state == TTY_PORT_FREE) {
				found = 1;
				tp = candidate;
				slot = index;
				break;
			}
		}

		/* Every number is taken. */
		if (found == 0U) {
			spin_unlock_irqrestore(&tty_port_registry_lock, irq);
			if (spare != NULL)
				kern_free(spare);
			return ENOSPC;
		}

		/* A slot used before is reserved with its memory. */
		if (tp != NULL) {
			tp->index = slot;
			tty_port_state_set_locked(tp, TTY_PORT_RESERVED);
			spin_unlock_irqrestore(&tty_port_registry_lock, irq);
			break;
		}

		/* A slot never used takes the memory made for it. */
		if (spare != NULL) {
			tp = spare;
			spare = NULL;
			tp->index = slot;
			tty_port_state_set_locked(tp, TTY_PORT_RESERVED);
			__atomic_store_n(&tty_ports[slot], tp, __ATOMIC_RELEASE);
			spin_unlock_irqrestore(&tty_port_registry_lock, irq);
			break;
		}

		spin_unlock_irqrestore(&tty_port_registry_lock, irq);

		/* Makes the memory of the slot with no lock held. */
		spare = tty_port_allocate();
		if (spare == NULL)
			return ENOMEM;
	}

	/* Memory made for a slot that was not needed after all is given back. */
	if (spare != NULL)
		kern_free(spare);

	/* Succeeded: the slot is reserved. */
	*result = tp;
	return 0;
}

/*
 * Makes a serial port a terminal, /dev/ttyU<N>.
 *
 * The lowest free slot is reserved first; the setup and the node, which
 * may sleep, come with no lock held, and an error gives the slot back.
 */
int
tty_port_register(
	const struct tty_port_ops *ops,
	void *port,
	const struct tty_port_description *description,
	struct tty_port **result)
{
	struct tty_port *tp;
	struct cdev *node;
	unsigned long irq;
	dev_t device_number;
	char name[16];
	int error;

	/* A registration needs the driver's operations, a place for the result and a name. */
	if (ops == NULL || description == NULL || result == NULL)
		return EINVAL;
	if (description->driver == NULL)
		return EINVAL;

	/* The speeds the port takes are a range of at least one. */
	if (description->baud_min == 0U || description->baud_min > description->baud_max)
		return EINVAL;

	/* Reserves the lowest free slot. */
	error = tty_port_reserve(&tp);
	if (error != 0)
		return error;

	/* Sets the reserved slot up. */
	tty_port_prepare(tp, ops, port, description);

	/* Publishes the node ttyU<N>. */
	kern_snprintf(name, sizeof(name), "%s%u", TTY_PORT_NAME, tp->index);
	device_number = (dev_t)(TTY_PORT_DEVICE_BASE + tp->index);
	error = cdev_register_managed(name, device_number, &tty_port_cdev_ops, tp, NULL, &node);
	if (error != 0) {
		irq = spin_lock_irqsave(&tty_port_registry_lock);

		tty_port_state_set_locked(tp, TTY_PORT_FREE);

		spin_unlock_irqrestore(&tty_port_registry_lock, irq);

		return error;
	}

	/* Publishes the line's operations last, so that whoever sees them sees the line's fields above. */
	__atomic_store_n(&tp->line.ops, &tty_port_line_ops, __ATOMIC_RELEASE);

	/* Makes the node the port's and the port live, so that opens find it. */
	irq = spin_lock_irqsave(&tty_port_registry_lock);

	tp->node = node;
	tty_port_state_set_locked(tp, TTY_PORT_LIVE);

	spin_unlock_irqrestore(&tty_port_registry_lock, irq);

	/* Tells which node is which port. */
	if (description->detail != NULL)
		kern_logf_debug(KERN_LOG_CLASS_USB, "%s: %s %s\n", name, tp->driver, tp->detail);
	else
		kern_logf_debug(KERN_LOG_CLASS_USB, "%s: %s\n", name, tp->driver);

	/* Succeeded: the port is a terminal. */
	*result = tp;
	return 0;
}

/*
 * Reports the number N of a port's /dev/ttyU<N>.
 */
unsigned
tty_port_number(
	const struct tty_port *tp)
{
	/* Reports the number, which the registration set and nothing changes until the port is released. */
	return tp->index;
}

/*
 * Gives a port's driver the output written to its terminal.
 *
 * The oldest bytes go first.  Nothing is given while output is stopped
 * (IXON or TCOOFF), or once the port was taken from its driver.  The
 * writers waiting for room in the ring are woken, and so are those that
 * poll for it.
 */
size_t
tty_port_output_take(
	struct tty_port *tp,
	uint8_t *buffer,
	size_t capacity)
{
	unsigned long irq;
	unsigned stopped;
	unsigned wanted;
	unsigned taken;

	/* Reads whether flow control holds the output back. */
	irq = spin_lock_irqsave(&tp->tty.lock);

	stopped = tp->tty.output_stopped;

	spin_unlock_irqrestore(&tp->tty.lock, irq);

	/* Output that is stopped stays in the ring. */
	if (stopped != 0U)
		return 0;

	/* The ring never holds more than its size, so a larger capacity asks for no more. */
	wanted = TTY_PORT_OUTPUT_MAX;
	if (capacity < (size_t)wanted)
		wanted = (unsigned)capacity;

	/* Takes the oldest bytes, unless the driver was taken from the port. */
	irq = spin_lock_irqsave(&tp->lock);

	taken = 0;
	if (tp->ops != NULL)
		taken = tty_port_ring_take(&tp->ring, buffer, wanted);

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Nothing taken, nothing changed for the writers. */
	if (taken == 0U)
		return 0;

	/* The ring has room now: the writers and drains waiting on it go on, and so do the pollers for room. */
	waitq_wake_all(&tp->output_waitq);
	poll_notify();

	/* Reports the bytes handed to the driver. */
	return (size_t)taken;
}

/*
 * Runs bytes a port received through its terminal's line discipline.
 *
 * A byte is taken only when the input queue surely has room for every
 * place it may take there, so the line discipline never drops a byte that
 * was taken for want of room.  The line discipline drops a byte for want
 * of room by two tests, on the queue as it is when the byte is added:
 *
 *   canonical text:  input_used + places > TTY_INPUT_MAX - 1
 *   raw:             input_used + places > TTY_INPUT_MAX
 *
 * where places is 1 to TTY_INPUT_BYTES_MAX (PARMRK marks).  The admission
 * takes the byte only when TTY_INPUT_MAX - input_used is at least
 * TTY_PORT_INPUT_COST_MAX, and one more in canonical mode; with places
 * at most that cost, neither test can then refuse the byte.  (A line that
 * grows to the longest canonical line is cut by the line discipline
 * whatever the room; that is a rule about lines, not about room.)  The
 * room cannot shrink between the admission and the feed: the bytes of a
 * port's terminal are added by this function only, called by the driver's
 * one worker, and the readers only remove them.  A change of the terminal
 * mode from raw to canonical in that very gap may still make a byte miss
 * the one place it needed; the line discipline then drops it as it drops
 * any byte that finds the queue full.
 *
 * When a byte has to wait, room_wanted is raised before the room is
 * looked at once more, so that a reader that makes room afterwards finds
 * it raised and tells the driver, and a reader that made room before is
 * seen by the second look.  Whoever lowers it owes the driver one
 * input_room call.
 */
size_t
tty_port_input(
	struct tty_port *tp,
	const uint8_t *bytes,
	size_t count,
	enum tty_line_error error)
{
	struct tty *tty;
	enum tty_port_input_action action;
	unsigned long irq;
	unsigned soft_cflag;
	unsigned expected;
	unsigned opens;
	unsigned released;
	size_t taken;
	int driver_gone;

	tty = &tp->tty;

	/* Reads whether anybody can read what arrives: a port with no file open, or no driver, takes it all and drops it. */
	irq = spin_lock_irqsave(&tp->lock);

	opens = tp->opens;
	driver_gone = 0;
	if (tp->ops == NULL)
		driver_gone = 1;

	spin_unlock_irqrestore(&tp->lock, irq);

	if (opens == 0U || driver_gone != 0)
		return count;

	/* A receiver that CREAD switched off drops what arrives (XBD 11.2.4). */
	irq = spin_lock_irqsave(&tp->line.lock);

	soft_cflag = tp->line.soft_cflag;

	spin_unlock_irqrestore(&tp->line.lock, irq);

	if ((soft_cflag & CREAD) == 0U)
		return count;

	/* Runs the bytes through the line discipline one at a time, for as long as the queue has room for one. */
	taken = 0;
	while (taken < count) {
		/* Decides whether the next byte surely fits. */
		action = tty_port_input_decide(tty);

		if (action == TTY_PORT_INPUT_WAIT) {
			/*
			 * Asks to be told when a reader makes room, then looks
			 * again, so that room made between the two looks is not
			 * missed.
			 */
			__atomic_store_n(&tp->room_wanted, 1U, __ATOMIC_SEQ_CST);
			action = tty_port_input_decide(tty);

			/* Still no room: the driver waits for input_room, and offers the rest again. */
			if (action == TTY_PORT_INPUT_WAIT)
				break;

			/*
			 * Room came in between.  Lowers the request ourselves
			 * unless a reader did, and tells the driver, which
			 * offers the byte again.
			 */
			expected = 1U;
			released = (unsigned)__atomic_compare_exchange_n(&tp->room_wanted, &expected, 0U, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
			if (released != 0U)
				tty_port_input_room(tp);

			break;
		}

		/* Runs the byte through the terminal: queued, or dropped by the line discipline where no reader would make room. */
		tty_input_feed(tty, bytes[taken], error);
		taken++;
	}

	/* Reports how many bytes the terminal took. */
	return taken;
}

/*
 * Hangs a port's terminal up for a carrier that fell.
 *
 * The terminal is hung up as the withdrawal of the port does it, and the
 * writers and drains that wait for room in the ring are woken to find the
 * hangup, as are the pollers.  The ring and the driver are left alone: the
 * driver sends what it was given, and the last close empties the ring.
 */
static void
tty_port_hangup(
	struct tty_port *tp)
{
	/* Reads end, writes fail, the session loses the terminal. */
	tty_hangup(&tp->tty);

	/* Wakes the writers and drains waiting on the ring, and the pollers. */
	waitq_wake_all(&tp->output_waitq);
	poll_notify();
}

/*
 * Tells a port's terminal the state of the modem lines the port reads.
 *
 * A carrier that rises lets the opens waiting for it go on.  One that
 * falls on a line that watches it (CLOCAL clear) hangs the terminal up,
 * when the hardware is open; the hangup lasts until the last file closes.
 */
void
tty_port_modem_status(
	struct tty_port *tp,
	unsigned lines)
{
	enum tty_port_carrier_action action;
	unsigned long irq;
	unsigned cflag;
	unsigned old_lines;
	unsigned opened;

	/* Reads the line's control modes; they are not read under the port's lock. */
	irq = spin_lock_irqsave(&tp->tty.lock);

	cflag = tp->tty.termios.c_cflag;

	spin_unlock_irqrestore(&tp->tty.lock, irq);

	/* Remembers the lines the hardware reports, and what they were. */
	irq = spin_lock_irqsave(&tp->lock);

	old_lines = tp->modem_in;
	tp->modem_in = lines & TTY_MODEM_INPUTS;
	action = tty_port_carrier_change(old_lines, tp->modem_in, cflag);
	opened = tp->opened;
	if (action == TTY_PORT_CARRIER_HANGUP && opened != 0U)
		tp->carrier_hungup = 1;

	spin_unlock_irqrestore(&tp->lock, irq);

	/* A carrier that rose lets the opens that wait for it go on. */
	if (action == TTY_PORT_CARRIER_RAISED)
		waitq_wake_all(&tp->open_waitq);

	/* A carrier that fell hangs the terminal up, as the withdrawal of the port does. */
	if (action == TTY_PORT_CARRIER_HANGUP && opened != 0U)
		tty_port_hangup(tp);
}

/*
 * Takes a port from its driver and hangs its terminal up.
 *
 * The state moves first, so that no open or registration takes the port
 * on; then the driver's operations are taken away, the terminal is hung up
 * and every sleeper woken, and the call waits for the operations of the
 * driver that are running.  No operation of the driver is called here.
 */
void
tty_port_withdraw(
	struct tty_port *tp)
{
	enum tty_port_state state;
	unsigned long registry_irq;
	unsigned long irq;
	unsigned calls;

	/* Withdraws a live port, and only once. */
	registry_irq = spin_lock_irqsave(&tty_port_registry_lock);

	state = tty_port_state_get(tp);
	if (state != TTY_PORT_LIVE) {
		spin_unlock_irqrestore(&tty_port_registry_lock, registry_irq);
		return;
	}
	tty_port_state_set_locked(tp, TTY_PORT_WITHDRAWN);

	spin_unlock_irqrestore(&tty_port_registry_lock, registry_irq);

	/* Stops the driver's operations from being begun. */
	irq = spin_lock_irqsave(&tp->lock);

	tp->ops = NULL;

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Hangs the terminal up: reads end, writes fail, and the controlling session loses it. */
	tty_hangup(&tp->tty);

	/* Wakes the writers, the drains, the opens waiting for the carrier and the pollers. */
	waitq_wake_all(&tp->output_waitq);
	waitq_wake_all(&tp->open_waitq);
	poll_notify();

	/* Waits out the driver operation that sleeps and is running now. */
	mutex_lock(&tp->line.mutex);
	mutex_unlock(&tp->line.mutex);

	/* Waits out the operations that never sleep. */
	for (;;) {
		irq = spin_lock_irqsave(&tp->lock);

		calls = tp->calls;

		spin_unlock_irqrestore(&tp->lock, irq);

		/* None is running: the driver is no longer called. */
		if (calls == 0U)
			break;

		/* Lets the running operations go on. */
		sched_yield();
	}
}

/*
 * Removes the node of a withdrawn port.
 *
 * The slot is free at once when no file of the port is open, and when the
 * last one closes otherwise.
 */
void
tty_port_release(
	struct tty_port *tp)
{
	struct cdev *node;
	unsigned long registry_irq;
	unsigned long irq;
	char name[16];

	/* A port released before has no node to remove. */
	node = tp->node;
	if (node == NULL)
		return;

	/* Names the node for the log before the number is free. */
	kern_snprintf(name, sizeof(name), "%s%u", TTY_PORT_NAME, tp->index);

	/* Removes the node first, so that the number may be registered again once the slot is free. */
	(void)cdev_unregister(node);
	cdev_release(node);

	/* Gives the slot back now when no file is open, and at the last close otherwise. */
	registry_irq = spin_lock_irqsave(&tty_port_registry_lock);
	irq = spin_lock_irqsave(&tp->lock);

	tp->node = NULL;
	if (tp->opens == 0U)
		tty_port_state_set_locked(tp, TTY_PORT_FREE);
	else
		tty_port_state_set_locked(tp, TTY_PORT_RELEASED);

	spin_unlock_irqrestore(&tp->lock, irq);
	spin_unlock_irqrestore(&tty_port_registry_lock, registry_irq);

	/* Tells which node went. */
	kern_logf_debug(KERN_LOG_CLASS_USB, "%s: removed\n", name);
}

/*
 * Counts one open file of a port fewer.
 *
 * The slot of a released port becomes free with its last file.
 */
static void
tty_port_opens_drop(
	struct tty_port *tp)
{
	enum tty_port_state state;
	unsigned long registry_irq;
	unsigned long irq;

	/* Counts the file out, and frees the slot of a released port when it was the last. */
	registry_irq = spin_lock_irqsave(&tty_port_registry_lock);
	irq = spin_lock_irqsave(&tp->lock);

	if (tp->opens != 0U)
		tp->opens--;
	state = tty_port_state_get(tp);
	if (tp->opens == 0U && state == TTY_PORT_RELEASED)
		tty_port_state_set_locked(tp, TTY_PORT_FREE);

	spin_unlock_irqrestore(&tp->lock, irq);
	spin_unlock_irqrestore(&tty_port_registry_lock, registry_irq);
}

/* Tells whether an open file still belongs to the live registration of its port. */
static int
tty_port_handle_live(
	const struct tty_port_handle *handle)
{
	enum tty_port_state state;
	unsigned generation;

	/* A file that never bound a port is not live. */
	if (handle == NULL)
		return 0;

	/* A file of an earlier registration of the slot is of a port that is gone. */
	generation = __atomic_load_n(&handle->tp->generation, __ATOMIC_ACQUIRE);
	if (generation != handle->generation)
		return 0;

	/* So is a file of a port that was withdrawn or released. */
	state = tty_port_state_get(handle->tp);
	if (state != TTY_PORT_LIVE)
		return 0;

	/* Succeeded: the port is live. */
	return 1;
}

/*
 * Begins a driver operation that never sleeps.
 *
 * The call is counted so that a withdrawal waits for it; the driver is
 * called with no lock held.  Reports the operations, or NULL when the port
 * was taken from its driver and nothing may be called.
 */
static const struct tty_port_ops *
tty_port_call_begin(
	struct tty_port *tp,
	void **port)
{
	const struct tty_port_ops *ops;
	unsigned long irq;

	/* Reads the driver and counts the call in, in one step. */
	irq = spin_lock_irqsave(&tp->lock);

	ops = tp->ops;
	if (ops != NULL) {
		/* A running call keeps a withdrawal waiting until it ends. */
		tp->calls++;
		*port = tp->port;
	}

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Reports the driver's operations, if there is a driver. */
	return ops;
}

/* Ends a driver operation that never sleeps. */
static void
tty_port_call_end(
	struct tty_port *tp)
{
	unsigned long irq;

	/* Counts the call out, which may let a withdrawal go on. */
	irq = spin_lock_irqsave(&tp->lock);

	if (tp->calls != 0U)
		tp->calls--;

	spin_unlock_irqrestore(&tp->lock, irq);
}

/* Tells the driver that the ring holds bytes for it. */
static void
tty_port_output_ready(
	struct tty_port *tp)
{
	const struct tty_port_ops *ops;
	void *port;

	/* A port without a driver has nobody to tell. */
	ops = tty_port_call_begin(tp, &port);
	if (ops == NULL)
		return;

	/* The driver wakes its worker to take the bytes. */
	ops->output_ready(port);

	tty_port_call_end(tp);
}

/* Has the driver send one flow-control byte ahead of the output not yet sent. */
static void
tty_port_send_control(
	struct tty_port *tp,
	uint8_t byte)
{
	const struct tty_port_ops *ops;
	void *port;

	/* A port without a driver has nowhere to send. */
	ops = tty_port_call_begin(tp, &port);
	if (ops == NULL)
		return;

	/* The driver queues the byte for its worker. */
	ops->send_control(port, byte);

	tty_port_call_end(tp);
}

/* Tells the driver that the terminal has room for input again. */
static void
tty_port_input_room(
	struct tty_port *tp)
{
	const struct tty_port_ops *ops;
	void *port;

	/* A port without a driver has nobody to tell. */
	ops = tty_port_call_begin(tp, &port);
	if (ops == NULL)
		return;

	/* The driver wakes its worker to offer the input it held back. */
	ops->input_room(port);

	tty_port_call_end(tp);
}

/*
 * Reads the driver of a port for a sleeping operation of its line.
 *
 * The port's mutex is held by the caller, which keeps a withdrawal from
 * returning until the operation ends, so the driver is not counted.
 * Reports the operations, or NULL when the port was taken from its driver
 * or its hardware is not open; nothing may then be called.
 */
static const struct tty_port_ops *
tty_port_line_driver(
	struct tty_port *tp,
	void **port)
{
	const struct tty_port_ops *ops;
	unsigned long irq;

	/* Reads the driver, and whether the hardware is open to be told anything. */
	irq = spin_lock_irqsave(&tp->lock);

	ops = tp->ops;
	if (ops != NULL && tp->opened == 0U)
		ops = NULL;
	*port = tp->port;

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Reports the driver's operations, if there is one to call. */
	return ops;
}

/* Reports what the port's hardware has: the settings the open and the changes reported. */
static void
tty_port_line_get(
	void *line,
	struct tty_line_settings *actual)
{
	struct tty_port *tp;
	unsigned long irq;

	tp = line;

	/* The port does not read its hardware; it keeps what the driver reported last. */
	irq = spin_lock_irqsave(&tp->line.lock);

	*actual = tp->line.actual;

	spin_unlock_irqrestore(&tp->line.lock, irq);
}

/* Changes the port's hardware settings through its driver. */
static unsigned
tty_port_line_set(
	void *line,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct tty_line_settings *actual)
{
	const struct tty_port_ops *ops;
	struct tty_port *tp;
	unsigned changed;
	void *port;

	tp = line;

	/* A port that cannot do hardware flow control is never asked to. */
	if ((tp->description.capabilities & TTY_PORT_CAN_RTSCTS) == 0U)
		items &= ~TTY_LINE_ITEM_FLOW;

	/* A port taken from its driver, or closed, changes nothing. */
	ops = tty_port_line_driver(tp, &port);
	if (ops == NULL)
		return 0;

	/* The driver says what it took, and the terminal keeps that. */
	changed = ops->set(port, wanted, items, actual);

	/* Succeeded: the items the driver changed. */
	return changed;
}

/* Raises or drops DTR and RTS together through the port's driver. */
static void
tty_port_line_modem(
	void *line,
	int assert)
{
	const struct tty_port_ops *ops;
	struct tty_port *tp;
	unsigned long irq;
	unsigned set;
	unsigned clear;
	void *port;
	int error;

	tp = line;

	/* A port taken from its driver, or closed, has no lines to drive. */
	ops = tty_port_line_driver(tp, &port);
	if (ops == NULL)
		return;

	/* Raises both lines, or drops both. */
	set = 0;
	clear = TTY_MODEM_OUTPUTS;
	if (assert != 0) {
		set = TTY_MODEM_OUTPUTS;
		clear = 0;
	}

	error = ops->modem(port, set, clear);
	if (error != 0)
		return;

	/* Remembers the lines given to the driver. */
	irq = spin_lock_irqsave(&tp->lock);

	tp->modem_out = set;

	spin_unlock_irqrestore(&tp->lock, irq);
}

/* Sends a break on the port's line for the given time, when its driver can. */
static void
tty_port_line_send_break(
	void *line,
	unsigned milliseconds)
{
	const struct tty_port_ops *ops;
	struct tty_port *tp;
	uint64_t deadline;
	uint64_t now;
	void *port;

	tp = line;

	/* A driver that cannot send a break does nothing. */
	if ((tp->description.capabilities & TTY_PORT_CAN_BREAK) == 0U)
		return;

	/* A port taken from its driver, or closed, has no line to break. */
	ops = tty_port_line_driver(tp, &port);
	if (ops == NULL)
		return;

	/* Starts the break, and gives up when the driver cannot. */
	if (ops->set_break(port, 1) != 0)
		return;

	/* Holds the break for the time, which a wakeup may cut short and the loop then resumes. */
	deadline = clock_ticks_ceil() + kern_ms_to_ticks(milliseconds);
	for (;;) {
		now = clock_ticks();
		if (now >= deadline)
			break;

		kern_thread_sleep_until(deadline);
	}

	/* Ends the break. */
	(void)ops->set_break(port, 0);
}

/* Waits a bounded time for the port's transmitter to empty, through its driver. */
static int
tty_port_line_drain(
	void *line)
{
	const struct tty_port_ops *ops;
	struct tty_port *tp;
	void *port;
	int error;

	tp = line;

	/* A port taken from its driver, or closed, has nothing in its transmitter that matters. */
	ops = tty_port_line_driver(tp, &port);
	if (ops == NULL)
		return 0;

	/* The driver says ETIMEDOUT when the time ran out. */
	error = ops->drain(port);

	/* Reports how the wait ended. */
	return error;
}

/* Has the port's driver send one flow-control byte; it never sleeps. */
static void
tty_port_line_send_control(
	void *line,
	uint8_t byte)
{
	struct tty_port *tp;

	tp = line;

	/* A counted call: a withdrawal waits for it, and none is made once the port is taken. */
	tty_port_send_control(tp, byte);
}

/*
 * Waits for the carrier of a port that was opened without ignoring it.
 *
 * The caller counted its file in and has no lock.  Sleeps while the
 * decision is to wait; a port that is taken, or released and registered
 * again, ends the wait with ENXIO, and a signal with EINTR.  Reports 0
 * when the open may go on.  The sequence of the wake queue is read before
 * the state is, so that a wake in between is not missed.
 */
static int
tty_port_open_wait(
	struct tty_port *tp,
	const struct tty_port_handle *handle,
	int nonblocking)
{
	enum tty_port_open_action action;
	unsigned long irq;
	uint64_t sequence;
	unsigned modem_in;
	unsigned cflag;
	int live;
	int error;

	for (;;) {
		/* Reads the wake queue first, then the conditions it announces changes of. */
		sequence = waitq_sequence(&tp->open_waitq);

		irq = spin_lock_irqsave(&tp->tty.lock);

		cflag = tp->tty.termios.c_cflag;

		spin_unlock_irqrestore(&tp->tty.lock, irq);

		irq = spin_lock_irqsave(&tp->lock);

		/* A file of this registration of a port that is live may wait. */
		live = tty_port_handle_live(handle);
		modem_in = tp->modem_in;
		action = tty_port_open_decide(live, cflag, modem_in, nonblocking);

		/* Ends the wait when the open may go on or cannot. */
		if (action != TTY_PORT_OPEN_WAIT) {
			spin_unlock_irqrestore(&tp->lock, irq);

			if (action == TTY_PORT_OPEN_REFUSE)
				return ENXIO;
			return 0;
		}

		/* Sleeps until the carrier rises, the line stops watching it, or the port is taken; EAGAIN means look again. */
		error = waitq_sleep(&tp->open_waitq, &tp->lock, sequence, 0, WAITQ_INTERRUPTIBLE);
		spin_unlock_irqrestore(&tp->lock, irq);
		if (error != 0 && error != EAGAIN)
			return error;
	}
}

/*
 * Decides whether the next received byte of a port's terminal surely fits
 * its input queue.
 */
static enum tty_port_input_action
tty_port_input_decide(
	struct tty *tty)
{
	enum tty_port_input_action action;
	unsigned long irq;

	/* Reads the queue and the mode together, so that the answer matches one state of the terminal. */
	irq = spin_lock_irqsave(&tty->lock);

	action = tty_port_input_admit(tty->input_used, tty->line_used, TTY_INPUT_MAX, tty->termios.c_lflag);

	spin_unlock_irqrestore(&tty->lock, irq);

	/* Reports what to do with the byte. */
	return action;
}

/*
 * Puts one unit of output in a port's ring, waiting for room unless told
 * not to.
 *
 * The unit goes in whole or not at all.  The driver is told of the bytes
 * put by earlier calls (unkicked) before this one sleeps, as it would
 * otherwise never take them and make room.  Reports the length put,
 * -EAGAIN when it did not fit and waiting was not allowed, -EIO when the
 * port has no driver, was hung up or has no hardware open, and a negative
 * error when a signal ended the wait.
 */
static ssize_t
tty_port_output_bytes(
	struct tty_port *tp,
	const uint8_t *bytes,
	size_t length,
	int nonblocking,
	int *unkicked)
{
	unsigned long irq;
	uint64_t sequence;
	unsigned room;
	unsigned hungup;
	int error;

	/* Waits for room in the ring and puts the unit in. */
	irq = spin_lock_irqsave(&tp->lock);

	for (;;) {
		/* A port with no driver, no hardware open or a hangup takes no more output. */
		hungup = __atomic_load_n(&tp->tty.hungup, __ATOMIC_RELAXED);
		if (tp->ops == NULL || tp->opened == 0U || hungup != 0U) {
			spin_unlock_irqrestore(&tp->lock, irq);
			return -EIO;
		}

		/* The unit fits: puts it in. */
		room = tty_port_ring_room(&tp->ring);
		if (room >= (unsigned)length) {
			(void)tty_port_ring_put(&tp->ring, bytes, (unsigned)length);
			*unkicked = 1;

			spin_unlock_irqrestore(&tp->lock, irq);
			return (ssize_t)length;
		}

		/* A caller that must not wait is told to try again. */
		if (nonblocking) {
			spin_unlock_irqrestore(&tp->lock, irq);
			return -EAGAIN;
		}

		/* Tells the driver what it has not been told of, then looks at the ring again. */
		if (*unkicked) {
			spin_unlock_irqrestore(&tp->lock, irq);

			tty_port_output_ready(tp);
			*unkicked = 0;

			irq = spin_lock_irqsave(&tp->lock);
			continue;
		}

		/*
		 * Sleeps until the driver makes room.  EAGAIN means a wakeup
		 * came while the sleep had the lock dropped to look for signals,
		 * and the loop looks again.
		 */
		sequence = waitq_sequence(&tp->output_waitq);
		error = waitq_sleep(&tp->output_waitq, &tp->lock, sequence, 0, WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&tp->lock, irq);
			return -error;
		}
	}
}

/*
 * Waits until the driver has taken all the output of a port's ring.
 *
 * Reports 0 when the ring is empty, EINTR when a signal ended the wait,
 * and EIO when the port has no driver or was hung up.
 */
static int
tty_port_drain_ring(
	struct tty_port *tp)
{
	unsigned long irq;
	uint64_t sequence;
	unsigned hungup;
	int error;

	/* Sleeps while bytes remain and the driver can still take them. */
	irq = spin_lock_irqsave(&tp->lock);

	for (;;) {
		/* A port with no driver or a hangup will never take the rest. */
		hungup = __atomic_load_n(&tp->tty.hungup, __ATOMIC_RELAXED);
		if (tp->ops == NULL || hungup != 0U) {
			spin_unlock_irqrestore(&tp->lock, irq);
			return EIO;
		}

		/* The driver has taken everything. */
		if (tty_port_ring_used(&tp->ring) == 0U)
			break;

		/* Sleeps until the driver takes some; EAGAIN means look again. */
		sequence = waitq_sequence(&tp->output_waitq);
		error = waitq_sleep(&tp->output_waitq, &tp->lock, sequence, 0, WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&tp->lock, irq);
			return error;
		}
	}

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Succeeded: the ring is empty. */
	return 0;
}

/*
 * Waits a bounded time until the driver has taken the output of a port's
 * ring.
 *
 * The last close uses it so that what a program wrote is sent before the
 * hardware is closed, without a driver that does not take it holding the
 * close for ever.  A signal does not end the wait.
 */
static void
tty_port_wait_ring_empty(
	struct tty_port *tp,
	unsigned milliseconds)
{
	unsigned long irq;
	uint64_t deadline;
	uint64_t sequence;
	uint64_t now;
	unsigned used;
	int error;

	/* A wait never ends early, so the deadline rounds the time up. */
	deadline = clock_ticks_ceil() + kern_ms_to_ticks(milliseconds);

	/* Sleeps until the ring is empty, the driver is gone, or the time has passed. */
	irq = spin_lock_irqsave(&tp->lock);

	for (;;) {
		/* A port with no driver sends nothing more. */
		if (tp->ops == NULL)
			break;

		/* The driver has taken everything. */
		used = tty_port_ring_used(&tp->ring);
		if (used == 0U)
			break;

		/* The time has passed. */
		now = clock_ticks();
		if (now >= deadline)
			break;

		/* Sleeps until the driver takes some or the deadline; EAGAIN means look again. */
		sequence = waitq_sequence(&tp->output_waitq);
		error = waitq_sleep(&tp->output_waitq, &tp->lock, sequence, deadline, 0);
		if (error != 0 && error != EAGAIN)
			break;
	}

	spin_unlock_irqrestore(&tp->lock, irq);
}

/*
 * Discards the output a port's ring holds.
 *
 * Reports 0, or EIO when the port has no driver.
 */
static int
tty_port_flush_ring(
	struct tty_port *tp)
{
	unsigned long irq;

	/* Empties the ring while the driver is there. */
	irq = spin_lock_irqsave(&tp->lock);

	if (tp->ops == NULL) {
		spin_unlock_irqrestore(&tp->lock, irq);
		return EIO;
	}

	tty_port_ring_clear(&tp->ring);

	spin_unlock_irqrestore(&tp->lock, irq);

	/* The writers have room now, and so do the pollers for it. */
	waitq_wake_all(&tp->output_waitq);
	poll_notify();

	/* Succeeded: the ring is empty. */
	return 0;
}

/*
 * Readies the hardware for the first open file of a port.
 *
 * The port's mutex is held.  Nothing is done when the hardware is ready
 * already.  The terminal's input and hangup of an earlier use are
 * dropped, the driver opens with the settings the line has, and the modem
 * lines go up unless a speed of B0 holds them down.
 */
static int
tty_port_first_open(
	struct tty_port *tp)
{
	const struct tty_port_ops *ops;
	struct tty_line_settings settings;
	struct tty_line_settings actual;
	unsigned long irq;
	unsigned soft_cflag;
	unsigned hungup;
	unsigned opened;
	void *port;
	int error;

	/* Reads the driver and whether it is open; the mutex keeps the driver from being withdrawn meanwhile. */
	irq = spin_lock_irqsave(&tp->lock);

	ops = tp->ops;
	port = tp->port;
	opened = tp->opened;

	spin_unlock_irqrestore(&tp->lock, irq);

	/* The hardware is ready: this open only shares it. */
	if (opened != 0U)
		return 0;

	/* A port that was withdrawn has no hardware to ready. */
	if (ops == NULL)
		return ENXIO;

	/* Starts a new use of the terminal with no input, no hangup and output going. */
	irq = spin_lock_irqsave(&tp->tty.lock);

	tty_port_quiet_locked(&tp->tty);

	spin_unlock_irqrestore(&tp->tty.lock, irq);

	/* Clears the carrier hangup and the debt of input room of an earlier use. */
	irq = spin_lock_irqsave(&tp->lock);

	tp->carrier_hungup = 0;
	__atomic_store_n(&tp->room_wanted, 0U, __ATOMIC_RELEASE);

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Opens the hardware with the settings the line has. */
	tty_line_snapshot(&tp->line, &settings, &soft_cflag, &hungup);
	kern_memset(&actual, 0, sizeof(actual));
	error = ops->open(port, &settings, &actual);
	if (error != 0)
		return EIO;

	/* A port without hardware flow control reports none, whatever the driver wrote. */
	if (tp->line.flow_capable == 0U)
		actual.flow = TTY_LINE_FLOW_NONE;

	/* Remembers what the hardware took. */
	irq = spin_lock_irqsave(&tp->line.lock);

	tp->line.actual = actual;

	spin_unlock_irqrestore(&tp->line.lock, irq);

	/* Marks the hardware open, so that the last close closes it. */
	irq = spin_lock_irqsave(&tp->lock);

	tp->opened = 1;

	spin_unlock_irqrestore(&tp->lock, irq);

	/* A speed of B0 holds DTR and RTS down; any other speed raises them. */
	if (hungup != 0U)
		return 0;

	/* Raises DTR and RTS. */
	error = ops->modem(port, TTY_MODEM_OUTPUTS, 0);
	if (error != 0)
		return 0;

	/* Remembers the lines given to the driver. */
	irq = spin_lock_irqsave(&tp->lock);

	tp->modem_out = TTY_MODEM_OUTPUTS;

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Succeeded: the hardware is ready. */
	return 0;
}

/*
 * Quiets the hardware when the file closing is the last one of a port.
 *
 * The port's mutex is held.  The driver is told to drain, DTR and RTS
 * drop when HUPCL is set, and the driver closes.  A port that was
 * withdrawn has no driver to tell.
 */
static void
tty_port_last_close(
	struct tty_port *tp)
{
	const struct tty_port_ops *ops;
	unsigned long irq;
	unsigned opened;
	unsigned last;
	unsigned cflag;
	unsigned hungup;
	void *port;

	/* Reads whether this is the last file, and the driver. */
	irq = spin_lock_irqsave(&tp->lock);

	last = tp->opens == 1U;
	ops = tp->ops;
	port = tp->port;
	opened = tp->opened;

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Another file is open, or the hardware was never readied: nothing to quiet. */
	if (last == 0U || opened == 0U)
		return;

	/* A withdrawn port has no driver to tell; its hardware is gone. */
	if (ops != NULL) {
		/* Gives the driver a bounded time to take what the programs wrote. */
		tty_port_wait_ring_empty(tp, TTY_PORT_CLOSE_DRAIN_MS);

		/* Waits for what the driver took to leave the wire. */
		(void)ops->drain(port);

		/* Reads whether HUPCL asks for the modem lines to drop. */
		irq = spin_lock_irqsave(&tp->tty.lock);

		cflag = tp->tty.termios.c_cflag;

		spin_unlock_irqrestore(&tp->tty.lock, irq);

		/* Drops DTR and RTS when HUPCL is set. */
		if ((cflag & HUPCL) != 0U)
			(void)ops->modem(port, 0, TTY_MODEM_OUTPUTS);

		/* Stops input and quiets the hardware. */
		ops->close(port);
	}

	/* Marks the hardware closed and drops the output not sent; the lines it reported are unknown now. */
	irq = spin_lock_irqsave(&tp->lock);

	tp->opened = 0;
	tp->modem_out = 0;
	tp->modem_in = 0;
	tty_port_ring_clear(&tp->ring);
	hungup = tp->carrier_hungup;
	tp->carrier_hungup = 0;

	spin_unlock_irqrestore(&tp->lock, irq);

	/*
	 * A hangup for a carrier that fell ends with the last file, so that
	 * the next open begins afresh.  A port that was withdrawn stays hung
	 * up; the state is read with the terminal's lock held, as the
	 * withdrawal moves it before it hangs the terminal up.
	 */
	if (hungup != 0U) {
		irq = spin_lock_irqsave(&tp->tty.lock);

		if (tty_port_state_get(tp) == TTY_PORT_LIVE)
			tp->tty.hungup = 0;

		spin_unlock_irqrestore(&tp->tty.lock, irq);
	}
}

/*
 * Opens a serial port's node.
 *
 * The open counts the file under the registry's lock, so a port released
 * and registered again between the checks and the count is not mistaken
 * for the one that was opened; the first file readies the hardware; an
 * open that may sleep waits for the carrier of a line that watches it; a
 * session leader without O_NOCTTY takes the port as its terminal.
 */
static int
tty_port_open(
	struct file *file)
{
	struct tty_port_handle *handle;
	struct tty_port *tp;
	struct process *process;
	enum tty_port_state state;
	const void *device;
	unsigned long registry_irq;
	unsigned long irq;
	int nonblocking;
	int error;

	/* Finds the port the node was opened on. */
	tp = cdev_file_node_data(file);
	if (tp == NULL)
		return ENXIO;
	device = file->f_inode->i_data;

	/* Allocates what the file keeps. */
	handle = kern_malloc(sizeof(*handle));
	if (handle == NULL)
		return ENFILE;

	/* Takes a live port by its node, and counts the file with the registration it belongs to. */
	registry_irq = spin_lock_irqsave(&tty_port_registry_lock);

	state = tty_port_state_get(tp);
	if (state != TTY_PORT_LIVE || tp->node != device) {
		spin_unlock_irqrestore(&tty_port_registry_lock, registry_irq);
		kern_free(handle);
		return ENXIO;
	}

	irq = spin_lock_irqsave(&tp->lock);

	tp->opens++;
	handle->tp = tp;
	handle->generation = tp->generation;

	spin_unlock_irqrestore(&tp->lock, irq);
	spin_unlock_irqrestore(&tty_port_registry_lock, registry_irq);

	/*
	 * Readies the hardware for the first file, one driver operation at a
	 * time.  A file that fails is counted out before the mutex is given
	 * up, so a close that follows sees how many files are open.
	 */
	mutex_lock(&tp->line.mutex);

	error = tty_port_first_open(tp);
	if (error != 0)
		tty_port_opens_drop(tp);

	mutex_unlock(&tp->line.mutex);

	/* Reports why the hardware could not be readied. */
	if (error != 0) {
		kern_free(handle);
		return error;
	}

	/*
	 * Waits for the carrier when the line watches it and the open may
	 * sleep, with no lock held.  An open that cannot go on is counted out
	 * as a close would, so the last one quiets the hardware.
	 */
	nonblocking = 0;
	if ((file_status_flags_get(file) & O_NONBLOCK) != 0)
		nonblocking = 1;
	error = tty_port_open_wait(tp, handle, nonblocking);
	if (error != 0) {
		mutex_lock(&tp->line.mutex);

		tty_port_last_close(tp);
		tty_port_opens_drop(tp);

		mutex_unlock(&tp->line.mutex);

		kern_free(handle);
		return error;
	}

	/* Binds the file to the port. */
	cdev_file_set_private(file, handle);

	/* A session leader without O_NOCTTY takes the port as its terminal. */
	process = NULL;
	if (curthread != NULL)
		process = curthread->proc;
	if (process != NULL &&
	    (file_status_flags_get(file) & O_NOCTTY) == 0 &&
	    process->session == process->pid)
		(void)tty_assign_controlling(&tp->tty, process);

	/* Wakes the pollers. */
	poll_notify();

	/* Succeeded: the file is open. */
	return 0;
}

/*
 * Closes an open file of a serial port.
 *
 * The last file quiets the hardware, under the port's mutex; the file is
 * counted out under the same mutex and after that work, so two closes at
 * once cannot both see another file open, and the slot is not given to a
 * new registration while this close still works on the port.
 */
static int
tty_port_close(
	struct file *file)
{
	struct tty_port_handle *handle;
	struct tty_port *tp;
	unsigned generation;

	handle = cdev_file_private(file);

	/* Ignores a file that never bound a port. */
	if (handle == NULL)
		return 0;

	/* A file of an earlier registration was never counted into this one. */
	tp = handle->tp;
	generation = __atomic_load_n(&tp->generation, __ATOMIC_ACQUIRE);
	if (generation == handle->generation) {
		/* Quiets the hardware when this is the last file, then counts the file out. */
		mutex_lock(&tp->line.mutex);

		tty_port_last_close(tp);
		tty_port_opens_drop(tp);

		mutex_unlock(&tp->line.mutex);
	}

	/* Gives up what the file kept. */
	kern_free(handle);
	cdev_file_set_private(file, NULL);

	/* Wakes the pollers. */
	poll_notify();

	/* Succeeded: the file is closed. */
	return 0;
}

/* Reads from a serial port's terminal; a port that is gone reads end of file. */
static ssize_t
tty_port_read(
	struct file *file,
	void *buffer,
	size_t size)
{
	struct tty_port_handle *handle;
	ssize_t result;
	int live;

	handle = cdev_file_private(file);

	/* A file that never bound a port cannot be read. */
	if (handle == NULL)
		return -EIO;

	/* A hung-up terminal reads end of file. */
	live = tty_port_handle_live(handle);
	if (live == 0)
		return 0;

	/* Reads the bytes, subject to job control. */
	result = tty_instance_read(&handle->tp->tty, file, buffer, size);

	/* Reports the bytes read, or why none were. */
	return result;
}

/* Writes to a serial port's terminal; a port that is gone fails with EIO. */
static ssize_t
tty_port_write(
	struct file *file,
	const void *buffer,
	size_t size)
{
	struct tty_port_handle *handle;
	ssize_t result;
	int live;

	handle = cdev_file_private(file);

	/* A file that never bound a port cannot be written. */
	if (handle == NULL)
		return -EIO;

	/* A hung-up terminal takes no output. */
	live = tty_port_handle_live(handle);
	if (live == 0)
		return -EIO;

	/* Writes the bytes, subject to job control and flow control. */
	result = tty_instance_write(&handle->tp->tty, file, buffer, size);

	/* Reports the bytes taken, or why none were. */
	return result;
}

/* Handles a terminal control request on a serial port; a port that is gone fails with EIO. */
static int
tty_port_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	struct tty_port_handle *handle;
	int error;
	int live;

	handle = cdev_file_private(file);

	/* A file that never bound a port takes no request. */
	if (handle == NULL)
		return EIO;

	/* A hung-up terminal takes no control request. */
	live = tty_port_handle_live(handle);
	if (live == 0)
		return EIO;

	/* Carries the request out on the terminal. */
	error = tty_ioctl_instance(&handle->tp->tty, file, request, argument);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the readiness of a serial port; a port that is gone is hung up. */
static int
tty_port_poll(
	struct file *file,
	short events,
	short *revents)
{
	struct tty_port_handle *handle;
	int error;
	int live;

	handle = cdev_file_private(file);

	/* A file that never bound a port, or no place for the answer, is refused. */
	if (handle == NULL || revents == NULL)
		return EINVAL;

	/* A hung-up terminal reports the hangup and nothing else. */
	live = tty_port_handle_live(handle);
	if (live == 0) {
		*revents = POLLHUP;
		return 0;
	}

	/* Reports what the terminal can do. */
	error = tty_instance_poll(&handle->tp->tty, file, events, revents);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Names the terminal of a serial port's file, which its input path names. */
static const void *
tty_port_async_key(
	struct file *file)
{
	struct tty_port_handle *handle;

	/* A file that never bound a port has none. */
	handle = cdev_file_private(file);
	if (handle == NULL)
		return NULL;

	/* Reports the port's terminal. */
	return &handle->tp->tty;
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
	termios->c_cc[VERASE] = 127;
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
 * Draws a bounded byte run on the console's screen.
 */
static void
tty_console_puts(
	const char *bytes,
	unsigned length)
{
	unsigned index;

	/* Draws every byte in order; the serial line already has them. */
	for (index = 0; index < length; index++)
		kern_text_draw((unsigned char)bytes[index]);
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
		/* Blanks the whole screen for 2, which leaves only plain cells, and from the cursor to the screen's end for none or 0. */
		if (amount == 2U) {
			for (row = 0; row < rows; row++)
				tty_clear_span(row, 0U, columns);
			(void)kern_text_set_cursor(0U, 0U);
			console_attribute_marked[vt] = 0;
		} else if (!amount_present || amount == 0U) {
			tty_clear_span(state_row, state_column,
				       columns - state_column);
			for (row = state_row + 1U; row < rows; row++)
				tty_clear_span(row, 0U, columns);
			(void)kern_text_set_cursor(state_row, state_column);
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
		kern_text_draw((unsigned char)byte);
		return;
	}

	/* Notes the cell the byte is about to fill; a board with no display reports nothing. */
	columns = 0;
	rows = 0;
	before_row = 0;
	before_column = 0;
	kern_text_get_size(&columns, &rows);
	kern_text_get_cursor(&before_row, &before_column, &shown);

	/* Draws the byte through the character path, which wraps and scrolls. */
	kern_text_draw((unsigned char)byte);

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

/*
 * Tells whether a byte goes to the display as it is when no escape sequence
 * is open: a printable byte, and the four controls every display carries out.
 */
static int
tty_render_is_text(
	unsigned char byte)
{
	/* The display moves the cursor for these. */
	if (byte == '\n' || byte == '\r' || byte == '\b' || byte == '\t')
		return 1;

	/* Any other control byte would be drawn as a character. */
	if (byte < 0x20U || byte == 0x7fU)
		return 0;

	/* Any other byte is shown. */
	return 1;
}

/*
 * Carries out a control byte the display does not know.
 *
 * A vertical tab and a form feed move down a row, as a line feed does.  The
 * others (the bell, the fill characters and the rest) show nothing and leave
 * the cursor where it is.
 */
static void
tty_render_control(
	unsigned vt,
	unsigned char byte)
{
	static const char line_feed = '\n';

	/* Only the two line movements have a meaning here. */
	if (byte == 0x0bU || byte == 0x0cU)
		tty_console_text(vt, &line_feed, 1U);
}

/*
 * Renders bytes of terminal output on the console: the serial line takes
 * them as they are, unless it has them already (to_line zero), and a console
 * with a screen also reads the escape sequences, across calls, and draws.
 */
static void
tty_render(
	unsigned vt,
	const char *bytes,
	size_t length,
	int to_line)
{
	struct tty_csi_parser *parser;
	enum tty_csi_result meaning;
	size_t index;
	size_t start;
	int is_text;
	int line_only;
	char byte;

	/* Ignores an empty write. */
	if (length == 0)
		return;

	/*
	 * Sends the bytes on the serial line as they are, escape sequences
	 * included, for the terminal at the other end to read.  A console that
	 * is the line alone is then done; its escape reader is never fed.
	 */
	if (to_line) {
		line_only = kern_text_line_write(bytes, length);
		if (line_only)
			return;
	}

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
		}

		/* Feeds one byte of an escape sequence to the console's reader. */
		byte = bytes[index];
		index++;
		meaning = tty_csi_feed(parser, (unsigned char)byte);

		/* Carries out what the byte meant to the reader. */
		switch (meaning) {
		case TTY_CSI_PLAIN:
			/* The byte is part of no sequence: text, or a control. */
			is_text = tty_render_is_text((unsigned char)byte);
			if (is_text)
				tty_console_text(vt, &byte, 1U);
			else
				tty_render_control(vt, (unsigned char)byte);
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

/*
 * Appends output to a console's history and renders it when active.
 *
 * An echo (echo nonzero) may come from an interrupt handler: it never
 * sleeps, and is left to a thread that is drawing, after that thread's own
 * output.  Other output comes from a thread and is drawn on return.
 */
static void
tty_echo(
	struct tty *tty,
	const char *bytes,
	size_t length,
	int echo)
{
	unsigned vt;
	unsigned long irq;
	size_t drop;

	/* Ignores a pseudo terminal or an empty write. */
	vt = (unsigned)(tty - console_ttys);
	if (vt >= TTY_VT_COUNT || length == 0)
		return;

	/* A thread waits for the one that is drawing. */
	if (!echo)
		mutex_lock(&console_show_mutex);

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
	vt_history_unsent[vt] += length;

	/* Draws an echo that no thread would draw, and leaves the rest to the thread. */
	if (vt == active_vt) {
		if (echo && console_unshown == 0) {
			/* Drawing rubs the cursor out, and no write follows an echo to show it again. */
			tty_render(vt, bytes, length, 1);
			kern_text_update_cursor();
			vt_history_unsent[vt] = 0;
		} else {
			console_unshown += length;
		}
	}

	spin_unlock_irqrestore(&console_output_lock, irq);

	/* Draws the thread's output, and the echoes that come meanwhile. */
	if (!echo) {
		tty_show_pending();
		mutex_unlock(&console_show_mutex);
	}
}

/*
 * Draws the undrawn end of the active console's history, a piece at a time.
 *
 * The caller holds console_show_mutex.  The lock is held only to copy a
 * piece, so drawing keeps interrupts off for one character at most.
 */
static void
tty_show_pending(
	void)
{
	char piece[64];
	const char *history_end;
	unsigned long irq;
	size_t length;
	size_t sent;

	/* Goes on until a look under the lock finds nothing undrawn. */
	length = 0;
	do {
		/* Counts the last piece as drawn, and copies the next one. */
		irq = spin_lock_irqsave(&console_output_lock);

		console_unshown -= length;

		/* Bytes that echoes pushed out of a full history are gone. */
		if (console_unshown > vt_history_used[active_vt])
			console_unshown = vt_history_used[active_vt];

		/* The line has every byte that is drawn. */
		if (vt_history_unsent[active_vt] > console_unshown)
			vt_history_unsent[active_vt] = console_unshown;

		/* The undrawn bytes that the line has already come first, in pieces of their own. */
		sent = console_unshown - vt_history_unsent[active_vt];
		length = console_unshown;
		if (sent != 0)
			length = sent;

		/* Copies what the piece has room for. */
		if (length > sizeof(piece))
			length = sizeof(piece);

		history_end = vt_history[active_vt] + vt_history_used[active_vt];
		kern_memcpy(piece, history_end - console_unshown, length);

		spin_unlock_irqrestore(&console_output_lock, irq);

		/* Draws the piece with interrupts on. */
		tty_render(active_vt, piece, length, sent == 0);
	} while (length != 0);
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
static void
tty_edit_remove_last_locked(
	struct tty *tty)
{
	/* Frees the newest slot of the queue. */
	tty->input_head = (tty->input_head + TTY_INPUT_MAX - 1U) % TTY_INPUT_MAX;
	tty->input_used--;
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

/*
 * Gives the bytes a typed byte is echoed as, and reports how many: a control
 * character is caret notation under ECHOCTL, and every other byte is itself.
 */
static unsigned
tty_echo_form(
	const struct tty *tty,
	uint8_t byte,
	uint8_t *form)
{
	/* A control byte other than the newline and the tab shows as two characters. */
	if ((tty->termios.c_lflag & ECHOCTL) != 0 &&
	    ((byte < 0x20U && byte != '\n' && byte != '\t') || byte == 0x7fU)) {
		form[0] = '^';
		form[1] = (uint8_t)(byte + '@');
		if (byte == 0x7fU)
			form[1] = '?';

		return 2U;
	}

	/* Succeeded: the byte is shown as it is. */
	form[0] = byte;
	return 1U;
}

/* Echoes a byte, showing a control character as caret notation. */
static void
tty_echo_character(
	const struct tty *tty,
	struct tty_input_result *result,
	uint8_t byte)
{
	uint8_t form[2];
	unsigned length;
	unsigned i;

	/* Finds what the byte is shown as. */
	length = tty_echo_form(tty, byte, form);

	/* Appends each byte of it. */
	for (i = 0;
	     i < length;
	     i++)
		tty_echo_append(result, form[i]);
}

/* Echoes the wiping of columns to the left of the cursor. */
static void
tty_echo_rub_out(
	struct tty_input_result *result,
	unsigned columns)
{
	/* Each column is a backspace, a blank over it and a backspace. */
	while (columns != 0) {
		tty_echo_append(result, '\b');
		tty_echo_append(result, ' ');
		tty_echo_append(result, '\b');
		columns--;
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

	/* VERASE takes back the last character of the line. */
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

/*
 * Counts the column the echo of the line being edited ends in, by running the
 * echo of the whole line again through the output processing from the column
 * it began in, without sending it.  Bytes at the end that finish no character
 * take the column of a replacement.
 */
static unsigned
tty_edit_column(
	const struct tty *tty)
{
	struct tty_column at;
	struct tty_output_step step;
	unsigned oflag;
	unsigned edit_length;
	unsigned length;
	unsigned offset;
	unsigned i;
	uint8_t form[2];
	uint8_t byte;

	/* The tab, the backspace and the return work only with the output processing on. */
	oflag = tty->termios.c_oflag | OPOST;
	at = tty->line_column;
	edit_length = tty->input_used - tty->line_used;

	/* Runs each byte of the line as its echo shows it. */
	for (offset = 0;
	     offset < edit_length;
	     offset++) {
		byte = tty->input[tty_input_index(tty, tty->line_used + offset)];
		length = tty_echo_form(tty, byte, form);
		for (i = 0;
		     i < length;
		     i++)
			tty_output_process(oflag, &at, form[i], &step);
	}

	/* A character still waiting for bytes shows as one replacement. */
	if (at.remaining != 0)
		at.column++;

	/* Succeeded: the column the echo of the line ends in. */
	return at.column;
}

/*
 * Takes back the last character of the line being edited, which is not
 * empty, with every byte of it.  A character of no column, such as a
 * combining mark, is taken with the one before it, since the screen cannot
 * wipe the mark alone.
 */
static void
tty_edit_remove_character_locked(
	struct tty *tty)
{
	uint8_t bytes[4];
	unsigned edit_length;
	unsigned count;
	unsigned taken;
	unsigned columns;
	unsigned i;

	/* Takes characters until one with a column is gone or the line is empty. */
	do {
		edit_length = tty->input_used - tty->line_used;
		count = edit_length;
		if (count > sizeof(bytes))
			count = sizeof(bytes);

		/* Copies the end of the line, oldest first. */
		for (i = 0;
		     i < count;
		     i++)
			bytes[i] = tty->input[tty_input_index(tty, tty->line_used + edit_length - count + i)];

		/* Finds how many of them the last character has, and takes them back. */
		taken = tty_column_last_character(bytes, count, &columns);
		for (i = 0;
		     i < taken;
		     i++)
			tty_edit_remove_last_locked(tty);
	} while (columns == 0 && tty->input_used != tty->line_used);
}

/*
 * Starts a new screen line and echoes the line being edited on it, as VREPRINT
 * does, so that the screen shows it from a known column again.  An echo too
 * long for its room is cut short, and the screen then does not show the line.
 */
static void
tty_edit_reprint_locked(
	struct tty *tty,
	struct tty_input_result *result)
{
	struct tty_output_step step;
	unsigned edit_length;
	unsigned offset;

	/* The line begins where the newline leaves the cursor. */
	tty->line_column = tty->output_column;
	tty_output_process(tty->termios.c_oflag | OPOST, &tty->line_column, '\n', &step);
	tty->line_shown = 1;

	/* Echoes the newline and then each byte of the line. */
	tty_echo_append(result, '\n');
	edit_length = tty->input_used - tty->line_used;
	for (offset = 0;
	     offset < edit_length;
	     offset++)
		tty_echo_character(tty, result, tty->input[tty_input_index(tty, tty->line_used + offset)]);

	/* A full echo may have lost the end of the line. */
	if (result->echo_length == sizeof(result->echo))
		tty->line_shown = 0;
}

/*
 * Shows on the screen that the end of the line being edited was taken back
 * (ECHOE); before is the column its echo ended in.  The columns are wiped
 * where the screen shows the line as typed, and the line is shown again
 * otherwise.
 */
static void
tty_edit_show_taken_back_locked(
	struct tty *tty,
	struct tty_input_result *result,
	unsigned before)
{
	unsigned after;

	/* Nothing is shown unless the terminal echoes erasures. */
	if ((tty->termios.c_lflag & (ECHO | ECHOE)) != (ECHO | ECHOE))
		return;

	/* A line the screen does not show as typed cannot be wiped where it was. */
	if (!tty->line_shown) {
		tty_edit_reprint_locked(tty, result);
		return;
	}

	/* The echo ends further left now, unless what was taken had no column. */
	after = tty_edit_column(tty);
	if (before <= after)
		return;

	/* Too many columns to wipe: the line is shown again on a new row. */
	if (before - after > TTY_ECHO_RUBOUT_MAX) {
		tty_edit_reprint_locked(tty, result);
		return;
	}

	/* Wipes the columns taken back. */
	tty_echo_rub_out(result, before - after);
}

/* Takes back the trailing blanks of the line being edited, then the word before them. */
static void
tty_erase_word_locked(
	struct tty *tty,
	struct tty_input_result *result)
{
	unsigned before;
	uint8_t last;

	/* An empty line has no word to take. */
	if (tty->input_used == tty->line_used)
		return;

	/* The column the echo ends in before anything is taken. */
	before = tty_edit_column(tty);

	/* Takes back the blanks at the end of the line. */
	while (tty->input_used != tty->line_used) {
		last = tty_edit_last(tty);
		if (last != ' ' && last != '\t')
			break;

		tty_edit_remove_last_locked(tty);
	}

	/* Takes back the word before them, up to the previous blank. */
	while (tty->input_used != tty->line_used) {
		last = tty_edit_last(tty);
		if (last == ' ' || last == '\t')
			break;

		tty_edit_remove_last_locked(tty);
	}

	/* Wipes all of it from the screen at once. */
	tty_edit_show_taken_back_locked(tty, result, before);
}

/*
 * Takes back the whole line being edited, as the kill character does.
 *
 * ECHOKE wipes the line's columns from the screen, as the erase character
 * does, where the screen shows the line as typed and the echo has room for
 * them.  Otherwise the line is killed as ECHOK says.
 */
static void
tty_kill_line_locked(
	struct tty *tty,
	struct tty_input_result *result)
{
	unsigned lflag;
	unsigned start;
	unsigned column;
	unsigned columns;
	int wipe;

	/* The column the line began in, past a replacement for a character that was cut short there. */
	lflag = tty->termios.c_lflag;
	start = tty->line_column.column;
	if (tty->line_column.remaining != 0)
		start++;

	/* The columns the echo of the line takes, counted while the line is whole. */
	column = tty_edit_column(tty);
	columns = 0;
	if (column > start)
		columns = column - start;

	/* ECHOKE wipes a line the screen shows as typed, and an empty one needs no wiping. */
	wipe = 0;
	if ((lflag & (ECHO | ECHOKE)) == (ECHO | ECHOKE) &&
	    (tty->line_shown != 0 || tty->input_used == tty->line_used) &&
	    columns <= TTY_ECHO_RUBOUT_MAX)
		wipe = 1;

	/* Takes back the whole line: the queue ends with the completed lines. */
	tty->input_head = tty_input_index(tty, tty->line_used);
	tty->input_used = tty->line_used;

	/* Wipes the line's columns, or ends the row as ECHOK says. */
	if (wipe) {
		tty_echo_rub_out(result, columns);
	} else if ((lflag & ECHOK) != 0) {
		tty_echo_append(result, '\n');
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
	unsigned count;
	unsigned before;
	unsigned i;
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
		/* Takes back the last character typed, when the line has one. */
		if (edit_length == 0)
			break;

		/* Takes the character back and wipes its columns under ECHOE. */
		before = tty_edit_column(tty);
		tty_edit_remove_character_locked(tty);
		tty_edit_show_taken_back_locked(tty, result, before);

		break;
	case TTY_EDIT_KILL:
		/* Takes back the whole line, wiping it from the screen if ECHOKE asks. */
		tty_kill_line_locked(tty, result);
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
		tty_edit_reprint_locked(tty, result);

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

		/* The first byte of a line is echoed at the column the cursor is in now. */
		if (edit_length == 0) {
			tty->line_column = tty->output_column;
			tty->line_shown = 1;
		}

		/* A byte not echoed, or queued twice and echoed once, leaves the line not shown as it is. */
		if ((lflag & ECHO) == 0 || count != 1)
			tty->line_shown = 0;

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
			/* The character shows on the screen but is no part of a line kept under NOFLSH. */
			if ((lflag & ECHO) != 0) {
				tty_echo_character(tty, result, byte);
				tty->line_shown = 0;
			}

			/* The signal discards what is typed, unless NOFLSH keeps it. */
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
	struct signal_info stop_info;
	enum signal_job_stop_result job_stop;
	unsigned long irq;
	unsigned sequence;
	int decision;
	int signo;

	/* Only the controlling terminal applies job control. */
	if (!tty_process_controls(tty, process))
		return 0;

	/* Stops the process until it is in the foreground or must fail. */
	for (;;) {
		/*
		 * Notes the SIGCONTs sent so far before the foreground group is
		 * read: a shell's fg that comes after that ends the stop.
		 */
		sequence = process_continue_sequence(process);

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

		/* A thread that is to die or retire neither stops nor signals its group. */
		if (signal_fatal_pending(thread_current()) != SIGNAL_FATAL_NONE)
			return EINTR;

		/* A signal already deliverable is taken before the group is stopped. */
		if (signal_pending_unblocked(thread_current()))
			return EINTR;

		/*
		 * The default action consumes the signal by stopping this
		 * process.  Other members of the group receive an ordinary
		 * generated signal; excluding self avoids leaving a duplicate
		 * pending stop after SIGCONT.
		 */
		(void)process_signal_pgrp_except(process->session, process->pgrp,
		    signo, process);

		/* Stops, after telling a tracer of the signal if one traces the process. */
		kern_memset(&stop_info, 0, sizeof(stop_info));
		stop_info.code = SI_KERNEL;
		job_stop = signal_job_stop_current(thread_current(), signo,
		    &stop_info, sequence);

		/* A signal the tracer chose reaches user mode before the terminal is tried again. */
		if (job_stop == SIGNAL_JOB_STOP_INTERRUPT)
			return EINTR;

		/*
		 * The kill or the retirement that ended the stop wins over an
		 * access the terminal may now permit.
		 */
		if (signal_fatal_pending(thread_current()) != SIGNAL_FATAL_NONE)
			return EINTR;

		/*
		 * A signal that came during the stop reaches user mode before the
		 * terminal is tried again; the call restarts after an SA_RESTART
		 * handler and stops anew if the group is still in the background.
		 */
		if (signal_pending_unblocked(thread_current()))
			return EINTR;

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
	const struct termios *value,
	const struct termios *current)
{
	/* Refuses a missing request. */
	if (value == NULL)
		return 0;

	/*
	 * A terminal without a serial line has no wire, so a speed and a
	 * character size are carried from one end of a session to the other
	 * and nothing more.  The named speeds are all accepted; a number that
	 * names none of them is not, so that a caller is told rather than
	 * quietly given something else.  A terminal on a serial line is asked
	 * for what the line can take, and told what it took.
	 *
	 * A line may run at a speed without a name.  A caller that changes
	 * something else gives back the speeds it was told, so the speeds the
	 * terminal reports now are always accepted.
	 */
	if (!tty_speed_named(value->c_ispeed) &&
	    value->c_ispeed != current->c_ispeed)
		return 0;
	if (!tty_speed_named(value->c_ospeed) &&
	    value->c_ospeed != current->c_ospeed)
		return 0;

	/* Succeeded: both speeds are ones the terminal takes. */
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
	struct termios current_termios;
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
	int line_present;
	int closed;
	int readable_count;
	unsigned readable_bytes;
	struct tty_line_request line_request;

	/* Names the calling process, if the request came from one. */
	if (curthread != NULL)
		process = curthread->proc;
	else
		process = NULL;
	error = 0;
	index = 0;
	(void)index;

	/*
	 * A serial port whose hardware is closed takes no request that would
	 * act on the line or the cable; the requests that only read or only
	 * change the terminal's own state go on.
	 */
	closed = tty_port_hardware_closed(tty);
	if (closed != 0) {
		/* Refuses the requests that reach the line or the cable. */
		switch (request) {
		case TCSETS:
		case TCSETSW:
		case TCSETSF:
		case TCSBRK:
		case TCXONC:
			return EIO;
		default:
			break;
		}
	}

	switch (request) {
	case FIONREAD:
		/*
		 * Counts what a read could take now, as poll decides
		 * readability: the completed lines in canonical mode, the
		 * whole queue otherwise.  A line ended by the end-of-file
		 * character counts that character, which a read drops.
		 */
		irq = spin_lock_irqsave(&tty->lock);
		if ((tty->termios.c_lflag & ICANON) != 0)
			readable_bytes = tty->line_used;
		else
			readable_bytes = tty->input_used;
		spin_unlock_irqrestore(&tty->lock, irq);
		readable_count = (int)readable_bytes;
		error = copyout(&readable_count, argument, sizeof(readable_count));
		return error;
	case TCGETS:
		/* Copies the settings out. */
		irq = spin_lock_irqsave(&tty->lock);
		termios_value = tty->termios;
		spin_unlock_irqrestore(&tty->lock, irq);

		/* A console terminal on a serial line reports the line's own settings. */
		tty_line_get_termios(tty, &termios_value);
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

		/* Refuses a speed that has no name and is not the one the terminal reports now. */
		irq = spin_lock_irqsave(&tty->lock);
		current_termios = tty->termios;
		spin_unlock_irqrestore(&tty->lock, irq);
		tty_line_get_termios(tty, &current_termios);
		if (!tty_termios_valid(&termios_value, &current_termios))
			return EINVAL;
		if (request != TCSETS) {
			error = tty_backend_drain(tty, file);
			if (error != 0)
				return error;

			/* The line's transmitter empties too; a timeout does not stop the change. */
			tty_line_drain(tty);
		}

		/* Works out what the settings ask of the serial line, and whether the caller may. */
		line_present = tty_line_prepare(tty, &termios_value, &line_request);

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

		/* The echo of a line being edited may not look as the new settings would make it. */
		tty->line_shown = 0;

		/* Lets the readers and writers look at the new settings. */
		waitq_wake_all(&tty->read_waitq);
		waitq_wake_all(&tty->write_waitq);
		spin_unlock_irqrestore(&tty->lock, irq);
		if (flow_resumed)
			tty_backend_set_flow(tty, 0);

		/* Gives the serial line the shape, speed and modem state that were asked for. */
		if (line_present)
			tty_line_apply(tty, &line_request);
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
		if (error != 0)
			return error;

		/* Waits for the serial line's transmitter too. */
		tty_line_drain(tty);
		return 0;
	case TCSBRK:
		/* Drains the output, then sends a break when the terminal has a line that may be broken. */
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

		/* Waits for the line's transmitter, then breaks the line when the caller may. */
		tty_line_drain(tty);
		tty_line_break(tty, duration);
		return 0;
	default:
		return ENOTTY;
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

/*
 * Queues slave output for the master, waiting for room unless nonblocking.
 *
 * The bytes, which are never more than the ring holds, go in whole or not
 * at all, so that the master cannot read a part of them.  Reports the
 * length, or a negative error when nothing was queued.
 */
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

	irq = spin_lock_irqsave(&pair->lock);

	/* Sleeps for room while the master is open. */
	while (PTY_OUTPUT_MAX - pair->output_used < length) {
		if (nonblocking) {
			spin_unlock_irqrestore(&pair->lock, irq);
			return -EAGAIN;
		}

		if (!pair->active || !pair->master_open) {
			spin_unlock_irqrestore(&pair->lock, irq);
			return -EIO;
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
			return -error;
		}
	}

	/* Puts the bytes in the ring. */
	for (done = 0; done < length; done++) {
		pair->output[pair->output_head] = bytes[done];
		pair->output_head = (pair->output_head + 1U) % PTY_OUTPUT_MAX;
		pair->output_used++;
	}

	/* Tells the master once, when all of them are there. */
	waitq_wake_all(&pair->output_waitq);
	poll_notify();
	file_async_notify(pair);

	spin_unlock_irqrestore(&pair->lock, irq);

	/* Reports the bytes queued. */
	return (ssize_t)length;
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

/* Finds the serial port a terminal is, or NULL for a terminal that is not one. */
static struct tty_port *
tty_backend_port(
	const struct tty *tty)
{
	struct tty_port *tp;
	unsigned index;

	/* Looks for the slot whose terminal this is; a slot's memory is published once, with release order, and kept. */
	for (index = 0; index < TTY_PORT_MAX; index++) {
		tp = __atomic_load_n(&tty_ports[index], __ATOMIC_ACQUIRE);
		if (tp != NULL && &tp->tty == tty)
			return tp;
	}

	/* The terminal is not a serial port's. */
	return NULL;
}

/*
 * Tells a serial port's driver that a reader made room in the input queue.
 *
 * Only the call that lowers room_wanted from 1 owes the driver the
 * input_room call, so one request is answered once however many readers
 * and the input path race for it.
 */
static void
tty_backend_input_room(
	struct tty *tty)
{
	struct tty_port *tp;
	unsigned expected;
	unsigned owed;

	/* A terminal that is not a serial port has no driver to tell. */
	tp = tty_backend_port(tty);
	if (tp == NULL)
		return;

	/* Takes the request down, if one is up. */
	expected = 1U;
	owed = (unsigned)__atomic_compare_exchange_n(&tp->room_wanted, &expected, 0U, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	if (owed == 0U)
		return;

	/* The driver offers the input it held back. */
	tty_port_input_room(tp);
}

/*
 * Tells whether a terminal is a serial port whose hardware is not open.
 *
 * Reached from the controlling terminal, which may name a port after all
 * its files were closed and the hardware with them.
 */
static int
tty_port_hardware_closed(
	struct tty *tty)
{
	struct tty_port *tp;
	unsigned long irq;
	unsigned opened;

	/* A terminal that is not a serial port is never closed in this sense. */
	tp = tty_backend_port(tty);
	if (tp == NULL)
		return 0;

	/* Reads whether the driver's open has succeeded and its close not yet run. */
	irq = spin_lock_irqsave(&tp->lock);

	opened = tp->opened;

	spin_unlock_irqrestore(&tp->lock, irq);

	/* Not opened: the hardware is closed. */
	if (opened == 0U)
		return 1;

	/* Succeeded: the hardware is open. */
	return 0;
}

/* Tells a pseudo terminal master whether slave output is flow-stopped. */
static void
tty_backend_set_flow(
	struct tty *tty,
	unsigned stopped)
{
	struct pty_pair *pair;
	struct tty_port *tp;
	unsigned long irq;

	/*
	 * A serial port's driver is told when output may go on, since it has
	 * bytes to take that it was not allowed to; a console has no end to
	 * tell.
	 */
	pair = tty_backend_pair(tty);
	if (pair == NULL) {
		tp = tty_backend_port(tty);
		if (tp != NULL && stopped == 0U)
			tty_port_output_ready(tp);

		return;
	}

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
	struct tty_port *tp;
	unsigned long irq;
	uint64_t sequence;
	int error;

	pair = tty_backend_pair(tty);

	(void)file;

	/* Console writes reach the HAL synchronously and have no queued bytes; a serial port's are in its ring. */
	if (pair == NULL) {
		tp = tty_backend_port(tty);
		if (tp != NULL) {
			error = tty_port_drain_ring(tp);
			if (error != 0)
				return error;
		}

		return 0;
	}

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
	struct tty_port *tp;
	unsigned long irq;
	int error;

	pair = tty_backend_pair(tty);

	(void)file;

	/* A console has nothing queued; a serial port empties its ring. */
	if (pair == NULL) {
		tp = tty_backend_port(tty);
		if (tp != NULL) {
			error = tty_port_flush_ring(tp);
			if (error != 0)
				return error;
		}

		return 0;
	}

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
	struct tty_port *tp;
	ssize_t result;
	int nonblocking;

	/* A serial port's driver sends the character ahead of its output; a virtual console sends it on its serial line, if it has one. */
	pair = tty_backend_pair(tty);
	if (pair == NULL) {
		tp = tty_backend_port(tty);
		if (tp != NULL) {
			tty_port_send_control(tp, byte);
			return 0;
		}

		tty_line_send_control(tty, byte);
		return 0;
	}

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
 * byte or read.  A console sends on its serial line, which never waits, or
 * has nothing to send on when it has no line.
 */
static int
tty_send_control_now(
	struct tty *tty,
	uint8_t byte)
{
	struct pty_pair *pair;
	struct tty_port *tp;
	ssize_t written;

	/* A serial port's driver sends the character without waiting; a virtual console sends it on its serial line, if it has one. */
	pair = tty_backend_pair(tty);
	if (pair == NULL) {
		tp = tty_backend_port(tty);
		if (tp != NULL) {
			tty_port_send_control(tp, byte);
			return 0;
		}

		tty_line_send_control(tty, byte);
		return 0;
	}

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

	/* A reader made room, which a serial port's driver may be waiting to hear of. */
	tty_backend_input_room(tty);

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

/*
 * Gives the console's terminals the serial line they are shown on.
 *
 * The line's present settings are read once so that the terminals report
 * them.
 */
void
tty_console_set_line(
	const struct tty_line_ops *ops,
	void *line)
{
	struct tty_line_settings actual;
	const struct tty_line_ops *registered;
	unsigned long irq;

	/* Only one line is ever shown; a second registration is ignored. */
	registered = tty_line_ops_get(&console_line);
	if (registered != NULL)
		return;

	/* Takes the driver operations one at a time. */
	mutex_lock(&console_line.mutex);

	/* A registration that raced with this one has won. */
	registered = tty_line_ops_get(&console_line);
	if (registered != NULL) {
		mutex_unlock(&console_line.mutex);
		return;
	}

	/* Reads the settings the hardware has now. */
	ops->get(line, &actual);

	/* A line without hardware flow control reports none, whatever the driver left in the field. */
	if (console_line.flow_capable == 0U)
		actual.flow = TTY_LINE_FLOW_NONE;

	/* Remembers the driver's pointer and the settings before the operations are published. */
	irq = spin_lock_irqsave(&console_line.lock);

	console_line.line = line;
	console_line.actual = actual;

	spin_unlock_irqrestore(&console_line.lock, irq);

	/* Publishes the operations last, so a reader that sees them sees the pointer above. */
	__atomic_store_n(&console_line.ops, ops, __ATOMIC_RELEASE);

	mutex_unlock(&console_line.mutex);
}

/*
 * Counts an open of the console or one of its terminals.
 *
 * The first open raises the modem lines again when the last close dropped
 * them for HUPCL (POSIX.1-2024 XBD 11.1.10).
 */
void
tty_console_line_open(void)
{
	const struct tty_line_ops *ops;
	unsigned long irq;
	unsigned raise;

	/* Counts the open; the first one after a hangup close owes the lines a raise. */
	irq = spin_lock_irqsave(&console_line.lock);

	raise = 0;
	console_line.opens++;
	if (console_line.opens == 1U && console_line.dropped_by_close != 0U) {
		console_line.dropped_by_close = 0;
		raise = 1;
	}

	spin_unlock_irqrestore(&console_line.lock, irq);

	/* Nothing to raise unless the last close dropped the lines. */
	if (raise == 0)
		return;

	/* Without a driver there are no lines to raise. */
	ops = tty_line_ops_get(&console_line);
	if (ops == NULL)
		return;

	/* Raises DTR and RTS through the driver, one operation at a time. */
	mutex_lock(&console_line.mutex);

	ops->modem(console_line.line, 1);

	mutex_unlock(&console_line.mutex);
}

/*
 * Counts a close of the console or one of its terminals.
 *
 * The last close drops the modem lines when HUPCL is set (POSIX.1-2024
 * XBD 11.1.11), unless a speed of B0 already holds them down.
 */
void
tty_console_line_close(void)
{
	const struct tty_line_ops *ops;
	unsigned long irq;
	unsigned drop;

	/* Counts the close; the last one decides whether to hang the line up. */
	ops = tty_line_ops_get(&console_line);
	irq = spin_lock_irqsave(&console_line.lock);

	drop = 0;
	if (console_line.opens != 0U) {
		console_line.opens--;
	}

	/*
	 * The last close hangs up when a driver is there, HUPCL is set and
	 * the lines are not already down; dropped_by_close tells the next
	 * open that it owes them a raise.
	 */
	if (console_line.opens == 0U &&
	    ops != NULL &&
	    (console_line.soft_cflag & HUPCL) != 0U &&
	    console_line.hungup == 0U) {
		console_line.dropped_by_close = 1;
		drop = 1;
	}

	spin_unlock_irqrestore(&console_line.lock, irq);

	/* Nothing to drop unless HUPCL asked for it. */
	if (drop == 0)
		return;

	/* Drops DTR and RTS through the driver, one operation at a time. */
	mutex_lock(&console_line.mutex);

	ops->modem(console_line.line, 0);

	mutex_unlock(&console_line.mutex);
}

/* Tells whether a terminal is one of the console's virtual terminals. */
static int
tty_is_console(
	const struct tty *tty)
{
	/* A terminal below the console's array, such as a pseudo terminal, is not one. */
	if (tty < console_ttys)
		return 0;

	/* A terminal above the console's array is not one either. */
	if (tty >= console_ttys + TTY_VT_COUNT)
		return 0;

	/* Succeeded: the terminal is a virtual terminal. */
	return 1;
}

/* Finds the serial line a terminal is shown on, or NULL for a terminal that has none. */
static struct tty_line *
tty_line_of(
	struct tty *tty)
{
	struct tty_port *tp;

	/* A console's virtual terminal is shown on the console's line. */
	if (tty_is_console(tty) != 0)
		return &console_line;

	/* A serial port's terminal is shown on the port's own line. */
	tp = tty_backend_port(tty);
	if (tp != NULL)
		return &tp->line;

	/* A pseudo terminal has no line. */
	return NULL;
}

/* Finds the pair a pseudo terminal slave belongs to, or NULL when the terminal is not a slave. */
static const struct pty_pair *
tty_slave_pair(
	const struct tty *tty)
{
	unsigned index;

	for (index = 0; index < PTY_MAX; index++) {
		if (&pty_pairs[index].slave == tty)
			return &pty_pairs[index];
	}

	return NULL;
}

/*
 * Reports the device number of a terminal, or zero when it is none of a
 * virtual terminal, a pseudo terminal slave and a serial port.
 *
 * The arrays are fixed and a terminal never moves, so the lookup takes no
 * lock and may run under a process's lock.
 */
uint32_t
tty_device_number(
	const struct tty *tty)
{
	const struct pty_pair *pair;
	const struct tty_port *tp;
	int console;

	/* A virtual terminal is numbered by its place in the array. */
	console = tty_is_console(tty);
	if (console)
		return TTY_VT_DEVICE_BASE + (uint32_t)(tty - console_ttys);

	/* A pseudo terminal slave is numbered by the N of its /dev/pts/N. */
	pair = tty_slave_pair(tty);
	if (pair != NULL)
		return TTY_PTS_DEVICE_BASE + (uint32_t)pair->index;

	/* A serial port is numbered by the N of its /dev/ttyU<N>. */
	tp = tty_backend_port(tty);
	if (tp != NULL)
		return (uint32_t)TTY_PORT_DEVICE_BASE + (uint32_t)tp->index;

	/* No node of its own. */
	return 0U;
}

/* Reports the serial line's driver operations, or NULL while no line is registered. */
static const struct tty_line_ops *
tty_line_ops_get(
	struct tty_line *line)
{
	const struct tty_line_ops *ops;

	/* Reads with acquire order, so the driver's pointer written before the publish is seen. */
	ops = __atomic_load_n(&line->ops, __ATOMIC_ACQUIRE);

	/* Reports the operations, if any. */
	return ops;
}

/*
 * Tells whether the caller may change the serial line's own settings.
 *
 * On the console's line the superuser may, and so may a process whose
 * controlling terminal is one of the console's terminals.  A line that is
 * not restricted may be changed by anyone who has the terminal open.
 * POSIX gives no rule for who may set a terminal, so a caller without the
 * right still has its other terminal settings applied; only the line is
 * left alone.
 */
static int
tty_line_permitted(
	struct tty_line *line)
{
	struct tty *controlling;
	int superuser;
	int console;

	/* A line that is not restricted is open to every caller. */
	if (line->restricted == 0U)
		return 1;

	/* A call from no thread cannot be a user's request. */
	if (curthread == NULL)
		return 0;

	/* The superuser may change the line. */
	superuser = cred_is_superuser(curthread->cred);
	if (superuser != 0)
		return 1;

	/* A process controlled by a console terminal may change the line it is shown on. */
	controlling = tty_controlling();
	if (controlling == NULL)
		return 0;

	/* A controlling terminal that is not a console's gives no right over the line. */
	console = tty_is_console(controlling);
	if (console == 0)
		return 0;

	/* Succeeded: the caller is on the console. */
	return 1;
}

/* Copies the line's state while the line's lock is held. */
static void
tty_line_snapshot(
	struct tty_line *line,
	struct tty_line_settings *settings,
	unsigned *soft_cflag,
	unsigned *hungup)
{
	unsigned long irq;

	/* Copies the three fields together, so a reader never sees half a change. */
	irq = spin_lock_irqsave(&line->lock);

	*settings = line->actual;
	*soft_cflag = line->soft_cflag;
	*hungup = line->hungup;

	spin_unlock_irqrestore(&line->lock, irq);
}

/* Replaces the line's part of a terminal's settings with the line's own. */
static void
tty_line_get_termios(
	struct tty *tty,
	struct termios *value)
{
	const struct tty_line_ops *ops;
	struct tty_line *line;
	struct tty_line_settings settings;
	unsigned soft_cflag;
	unsigned hungup;

	/* A pseudo terminal reports what it was given. */
	line = tty_line_of(tty);
	if (line == NULL)
		return;

	/* A terminal whose line has no driver reports what it was given too. */
	ops = tty_line_ops_get(line);
	if (ops == NULL)
		return;

	/* Writes the line's size, stops, parity, soft modes and speed into the settings. */
	tty_line_snapshot(line, &settings, &soft_cflag, &hungup);
	tty_line_fill_termios(value, &settings, soft_cflag, (int)hungup);
}

/*
 * Works out what a new set of terminal settings asks of the serial line.
 *
 * Reports zero when the terminal has no line.  A caller who may not change
 * the line asks for no change of it.
 */
static int
tty_line_prepare(
	struct tty *tty,
	const struct termios *value,
	struct tty_line_request *request)
{
	const struct tty_line_ops *ops;
	struct tty_line *line;
	struct tty_line_settings settings;
	unsigned soft_cflag;
	unsigned hungup;
	unsigned changes;
	int permitted;

	/* A pseudo terminal has no line to ask anything of. */
	line = tty_line_of(tty);
	if (line == NULL)
		return 0;

	/* A terminal whose line has no driver has none either. */
	ops = tty_line_ops_get(line);
	if (ops == NULL)
		return 0;

	/* Asks what the settings want of the line as it is now, within the speeds it takes. */
	tty_line_snapshot(line, &settings, &soft_cflag, &hungup);
	tty_line_request_make_bounded(value, &settings, line->baud_min, line->baud_max, request);

	/* A line that cannot do hardware flow control is never asked to. */
	if (line->flow_capable == 0U) {
		request->items &= ~TTY_LINE_ITEM_FLOW;
		request->wanted.flow = TTY_LINE_FLOW_NONE;
	}

	/* Tells whether the request would change the line at all. */
	changes = 0;
	if (request->items != 0U) {
		changes = 1;
	}

	/* A different set of soft modes is a change. */
	if (request->soft_cflag != (soft_cflag & TTY_LINE_SOFT_CFLAG)) {
		changes = 1;
	}

	/* Hanging up or raising the lines is a change. */
	if (request->hangup != (int)hungup) {
		changes = 1;
	}

	/* A request that changes nothing needs no right to make it. */
	if (changes == 0U)
		return 1;

	/* A caller who may not change the line leaves it as it is. */
	permitted = tty_line_permitted(line);
	if (permitted == 0) {
		request->items = 0;
		request->soft_cflag = soft_cflag & TTY_LINE_SOFT_CFLAG;
		request->hangup = (int)hungup;
	}

	/* Succeeded: the request is ready to apply. */
	return 1;
}

/*
 * Applies a prepared request to the serial line.
 *
 * The driver reports what it could take; the line's remembered settings
 * become what the hardware now has.
 */
static void
tty_line_apply(
	struct tty *tty,
	const struct tty_line_request *request)
{
	const struct tty_line_ops *ops;
	struct tty_line *line;
	struct tty_port *tp;
	struct tty_line_settings actual;
	unsigned long irq;
	unsigned soft_cflag;
	unsigned hungup;

	/* Nothing to apply without a line. */
	line = tty_line_of(tty);
	if (line == NULL)
		return;

	/* Nor without a driver. */
	ops = tty_line_ops_get(line);
	if (ops == NULL)
		return;

	/* One driver operation at a time. */
	mutex_lock(&line->mutex);

	tty_line_snapshot(line, &actual, &soft_cflag, &hungup);

	/* Changes the items the request names; the driver says what it took. */
	if (request->items != 0U)
		(void)ops->set(line->line, &request->wanted, request->items, &actual);

	/* A line without hardware flow control reports none, whatever the driver left in the field. */
	if (line->flow_capable == 0U)
		actual.flow = TTY_LINE_FLOW_NONE;

	/* Drops or raises the modem lines when the request's hangup differs. */
	if (request->hangup != 0 && hungup == 0U) {
		ops->modem(line->line, 0);
		hungup = 1;
	} else if (request->hangup == 0 && hungup != 0U) {
		ops->modem(line->line, 1);
		hungup = 0;
	}

	/* Remembers what the hardware has and the soft modes that were asked for. */
	irq = spin_lock_irqsave(&line->lock);

	line->actual = actual;
	line->hungup = hungup;
	line->soft_cflag = request->soft_cflag;

	spin_unlock_irqrestore(&line->lock, irq);

	mutex_unlock(&line->mutex);

	/* A port's open that waits for the carrier looks again: the new modes may ignore it. */
	tp = tty_backend_port(tty);
	if (tp != NULL)
		waitq_wake_all(&tp->open_waitq);
}

/* Waits for the serial line's transmitter to empty; a timeout is not an error here. */
static void
tty_line_drain(
	struct tty *tty)
{
	const struct tty_line_ops *ops;
	struct tty_line *line;

	/* A pseudo terminal has no transmitter to wait for. */
	line = tty_line_of(tty);
	if (line == NULL)
		return;

	/* A terminal whose line has no driver has none either. */
	ops = tty_line_ops_get(line);
	if (ops == NULL)
		return;

	/* Waits a bounded time; the driver says ETIMEDOUT when the time ran out, and the caller goes on. */
	mutex_lock(&line->mutex);

	(void)ops->drain(line->line);

	mutex_unlock(&line->mutex);
}

/*
 * Sends a break on the serial line for a caller who may.
 *
 * A duration of 0 is 250 ms (XSH tcsendbreak: at least 0.25 and not more
 * than 0.5 seconds); a larger one is 250 ms for each unit up to 2500 ms.
 */
static void
tty_line_break(
	struct tty *tty,
	int duration)
{
	const struct tty_line_ops *ops;
	struct tty_line *line;
	unsigned milliseconds;
	int permitted;

	/* A pseudo terminal has no break to send. */
	line = tty_line_of(tty);
	if (line == NULL)
		return;

	/* A terminal whose line has no driver has none either. */
	ops = tty_line_ops_get(line);
	if (ops == NULL)
		return;

	/* A caller who may not change the line only drains it. */
	permitted = tty_line_permitted(line);
	if (permitted == 0)
		return;

	/* Works out the length without overflowing. */
	milliseconds = tty_port_break_milliseconds(duration);

	/* Sends the break, which sleeps while it lasts. */
	mutex_lock(&line->mutex);

	ops->send_break(line->line, milliseconds);

	mutex_unlock(&line->mutex);
}

/* Sends one flow-control byte on the serial line, from any context; no line sends nothing. */
static void
tty_line_send_control(
	struct tty *tty,
	uint8_t byte)
{
	const struct tty_line_ops *ops;
	struct tty_line *line;

	/* A pseudo terminal has no serial line of this kind. */
	line = tty_line_of(tty);
	if (line == NULL)
		return;

	/* Without a driver there is no cable to send on. */
	ops = tty_line_ops_get(line);
	if (ops == NULL)
		return;

	/* The driver sends without sleeping, so an interrupt may reach here. */
	ops->send_control(line->line, byte);
}

/*
 * Queues the bytes a received error became, as they are.
 *
 * None of them is read as a special character: a mark's 0xff and 0x00 are
 * not text typed, and a null byte must not end a line.  A canonical line
 * takes them as text and keeps the room for its end; the 0xff is not
 * doubled, as the mark is already told apart by its place.  The echo shows
 * only the last byte, which is the byte the error stands for.
 */
static void
tty_input_literal_locked(
	struct tty *tty,
	const uint8_t *bytes,
	unsigned count,
	struct tty_input_result *result)
{
	unsigned lflag;
	unsigned edit_length;
	unsigned i;
	int fits;

	/* Starts with nothing to echo, signal or send. */
	kern_memset(result, 0, sizeof(*result));
	lflag = tty->termios.c_lflag;

	/* Canonical text keeps one byte of the queue and of the line for the line's end. */
	if ((lflag & ICANON) != 0) {
		edit_length = tty->input_used - tty->line_used;
		fits = 1;
		if (tty->input_used + count > TTY_INPUT_MAX - 1U) {
			fits = 0;
		}

		/* A line may not grow past {MAX_CANON} less its end. */
		if (edit_length + count > TTY_CANON_MAX - 1U) {
			fits = 0;
		}
	} else {
		fits = 1;
		if (tty->input_used + count > TTY_INPUT_MAX) {
			fits = 0;
		}
	}

	/* A run that does not fit is dropped whole, with the bell. */
	if (!fits) {
		tty_echo_queue_full(tty, result);
	} else {
		/* Adds every byte to the queue. */
		for (i = 0;
		     i < count;
		     i++)
			tty_input_append_locked(tty, bytes[i]);

		/* A character is readable as soon as it is queued, in character mode. */
		if ((lflag & ICANON) == 0)
			waitq_wake_all(&tty->read_waitq);

		/* Only the byte the error stands for is echoed, so the screen no longer shows the line as typed. */
		tty->line_shown = 0;

		/* Echoes the byte the error stands for. */
		if ((lflag & ECHO) != 0)
			tty_echo_character(tty, result, bytes[count - 1U]);
	}

	/* The queue may have filled far enough to ask the sender to stop. */
	tty_ixoff_check_locked(tty, result);

	/* Tells the caller to wake pollers and what output flags the echo goes out under. */
	result->notify = 1;
	result->output_flags = tty->termios.c_oflag;
	result->output_stopped = tty->output_stopped;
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
	if (result.notify) {
		poll_notify();
		file_async_notify(tty);
	}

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
	 * (grantpt), so that a person's program -- a terminal of the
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
	 * not the console's size or a size left by the pair's previous life.
	 */
	kern_memset(&pair->slave.winsize, 0, sizeof(pair->slave.winsize));
	pair->slave.session = 0;
	pair->slave.foreground_pgrp = 0;
	pair->slave.hungup = 0;
	pair->slave.output_stopped = 0;
	pair->slave.output_stopped_by_ixon = 0;
	pair->slave.literal_next = 0;
	kern_memset(&pair->slave.output_column, 0, sizeof(pair->slave.output_column));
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

/*
 * Hangs a terminal up.
 *
 * Reads end, writes fail, output that was stopped is let go, and the
 * sleepers wake to see it.  The session that controlled the terminal loses
 * it, and the foreground group of that session is sent SIGHUP and SIGCONT
 * once no lock is held.
 */
static void
tty_hangup(
	struct tty *tty)
{
	unsigned long irq;
	pid_t session;
	pid_t pgrp;
	uint64_t association_generation;

	session = 0;
	pgrp = 0;
	association_generation = 0;

	/* Hangs the terminal up and releases its session. */
	irq = spin_lock_irqsave(&tty->lock);

	tty->hungup = 1;
	tty->output_stopped = 0;
	tty->output_stopped_by_ixon = 0;
	session = tty->session;
	pgrp = tty->foreground_pgrp;
	association_generation = tty->association_generation;
	if (session > 0) {
		tty->session = 0;
		tty->foreground_pgrp = 0;
		tty_advance_association_locked(tty);
	}

	waitq_wake_all(&tty->read_waitq);
	waitq_wake_all(&tty->write_waitq);

	spin_unlock_irqrestore(&tty->lock, irq);

	/* Tells the owners that asked to be told, since a hung-up terminal reads as ended. */
	file_async_notify(tty);

	/* Tells the session's processes, with no lock held. */
	if (session > 0)
		process_controlling_tty_detach_session(session, tty,
		    association_generation);
	if (session > 0 && pgrp > 0) {
		(void)process_signal_pgrp(session, pgrp, SIGHUP);
		(void)process_signal_pgrp(session, pgrp, SIGCONT);
	}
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

	handle = file->f_data;
	deactivate = 0;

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
	tty_hangup(&pair->slave);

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
	unsigned readable_bytes;
	int readable_count;
	pid_t foreground;

	handle = file->f_data;
	error = 0;
	readable_bytes = 0;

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
	case FIONREAD:
		/* Counts the slave's output that a read of the master could take. */
		irq = spin_lock_irqsave(&pair->lock);
		if (!pty_handle_valid_locked(handle))
			error = EIO;
		else
			readable_bytes = pair->output_used;
		spin_unlock_irqrestore(&pair->lock, irq);
		if (error != 0)
			return error;
		readable_count = (int)readable_bytes;
		error = copyout(&readable_count, argument, sizeof(readable_count));
		return error;
	case TIOCGPGRP:
		/*
		 * Reports the slave's foreground group to the master, which can
		 * read and write the whole terminal already.  The pair's lock and
		 * the slave's are taken one after the other, never together.
		 */
		irq = spin_lock_irqsave(&pair->lock);
		if (!pty_handle_valid_locked(handle))
			error = EIO;
		spin_unlock_irqrestore(&pair->lock, irq);
		if (error != 0)
			return error;
		irq = spin_lock_irqsave(&pair->slave.lock);
		foreground = pair->slave.foreground_pgrp;
		spin_unlock_irqrestore(&pair->slave.lock, irq);
		error = copyout(&foreground, argument, sizeof(foreground));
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

/* Names the pair of a master, whose output queue the slave fills. */
static const void *
pty_master_async_key(
	struct file *file)
{
	struct pty_handle *handle;

	/* An unbound file has none. */
	handle = file->f_data;
	if (handle == NULL)
		return NULL;

	/* Reports the pair. */
	return handle->pair;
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

	/*
	 * Tells the master's owner that asked to be told, since the master reads
	 * the slave's close as a hangup.  It is done before the pair is made
	 * inactive, so that a master that reuses the pair is not told of this
	 * close, and with no lock held, as the notification takes its own.
	 */
	file_async_notify(pair);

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

/* Names the terminal of a slave, which the master's writes feed. */
static const void *
pty_slave_async_key(
	struct file *file)
{
	struct pty_handle *handle;

	/* An unbound file has none. */
	handle = file->f_data;
	if (handle == NULL)
		return NULL;

	/* Reports the slave's terminal. */
	return &handle->pair->slave;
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

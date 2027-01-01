/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the kernel log's path for the HAL's characters on the host.
 *
 * The kernel source src/kern/klog.c, with the line pool in it, is included
 * into this file, so the log runs as it is built.  Everything the log calls
 * outside the file is replaced here: the interrupt state and the CPU
 * number can be set by a case, the spin lock refuses a second take by the
 * CPU that holds it (the real one traps), the console's routine and the
 * debug console record what they are given, and the HAL's early console
 * records the characters that reach it.
 *
 * What the cases check:
 *   - a character the HAL prints reaches the ring once, and the console's
 *     routine once, when the log is loud; the ring and the debug console,
 *     and not the routine, when it is quiet;
 *   - a record of the kernel reaches the ring once and the routine once;
 *   - a CPU that holds the ring's lock can print without a trap or a wait:
 *     the line reaches the ring with the next record or the next read;
 *   - the line of one CPU is whole when two CPUs print together;
 *   - a character printed from the routine itself is recorded in a line of
 *     its own, and a third level is dropped and counted;
 *   - a record that must not wait brings the waiting lines in first;
 *   - a fatal stop's text goes after the HAL's waiting lines when the ring's
 *     lock is taken, and alone when it is not;
 *   - the routine that only draws never records;
 *   - the HAL's characters go to the console's routine for them and the
 *     kernel's records to the other, and without the first one the other
 *     draws both;
 *   - a CPU that is inside the console's lock when the HAL prints (an NMI
 *     or a fault) does not trap, and its line reaches the ring;
 *   - while the log is held (kern_log_hold_console()) the HAL's characters
 *     reach the ring and not the console, unless the class hal or every class
 *     is named, and a stop draws them again.  Built without
 *     KERN_TEST_KLOG_HELD, as for a HAL whose stops never reach the kernel,
 *     the held log still draws them.
 *
 * The kernel's string and print functions are the host's (the kcrt host
 * face), so the file is built with the host C library.
 *
 * Build and run from the top of the tree:
 *   cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -DKERN_UAPI_NATIVE \
 *      -DKERN_TEST_KLOG_HELD -fsanitize=address,undefined -fno-sanitize-recover=all \
 *      -Iinclude -Isrc tests/klog-hal-putc-host-test.c \
 *      -o build/tmp/klog-hal-putc-host-test
 *   build/tmp/klog-hal-putc-host-test
 *
 * The last line is "klog-hal-putc-host-test: PASS".
 */

#include "../src/kern/klog.c"

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);						\
			__builtin_abort();					\
		}							\
	} while (0)

/* The CPU the next call is made on, and the interrupt state of it. */
static unsigned test_cpu;
static int irq_enabled = 1;
static unsigned irq_disables;

/* What the stubs saw. */
static char drawn[4096];
static size_t drawn_length;
static char debug[4096];
static size_t debug_length;
static char early[4096];
static size_t early_length;
static unsigned progress_calls;

/* The routine of a case that prints from inside the drawing. */
static int reenter;

bool
hal_irq_disable(void)
{
	bool was;

	was = irq_enabled != 0;
	irq_enabled = 0;
	irq_disables++;
	return was;
}

void
hal_irq_enable(void)
{
	irq_enabled = 1;
}

unsigned
hal_cpu_current(void)
{
	return test_cpu;
}

void
spin_init(struct spinlock *lock, enum lock_rank rank, const char *name)
{
	memset(lock, 0, sizeof(*lock));
	lock->rank = rank;
	lock->name = name;
}

/* The lock a CPU holds: a second take by the same CPU is the trap of the real lock. */
static void
take(struct spinlock *lock)
{
	CHECK(!(lock->held.value != 0 && lock->owner_valid && lock->owner_cpu == test_cpu));
	CHECK(lock->held.value == 0);
	lock->held.value = 1;
	lock->owner_cpu = test_cpu;
	lock->owner_valid = 1;
}

static void
release(struct spinlock *lock)
{
	CHECK(lock->held.value != 0);
	lock->held.value = 0;
	lock->owner_valid = 0;
}

unsigned long
spin_lock_irqsave(struct spinlock *lock)
{
	unsigned long irq;

	irq = (unsigned long)hal_irq_disable();
	take(lock);
	return irq;
}

void
spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq)
{
	release(lock);
	if (irq != 0UL)
		hal_irq_enable();
}

int
spin_trylock(struct spinlock *lock)
{
	if (lock->held.value != 0) {
		CHECK(!(lock->owner_valid && lock->owner_cpu == test_cpu));
		return 0;
	}
	take(lock);
	return 1;
}

void
spin_unlock(struct spinlock *lock)
{
	release(lock);
}

void
kern_text_progress(void)
{
	progress_calls++;
}

void
kern_platform_debug_write(const char *text)
{
	size_t length;

	length = strlen(text);
	CHECK(debug_length + length < sizeof(debug));
	memcpy(debug + debug_length, text, length);
	debug_length += length;
}

/* The HAL's own path: the early console, or the kernel's once it is published. */
void (*kernel_putc)(int c);

void
hal_putc(int character)
{
	void (*published)(int);

	published = kernel_putc;
	if (published != NULL) {
		published(character);
		return;
	}
	CHECK(early_length < sizeof(early));
	early[early_length++] = (char)character;
}

uint64_t
clock_ticks(void)
{
	return 0;
}

uint64_t
kern_ticks_to_ms(uint64_t ticks)
{
	return ticks;
}

/* The routine that draws: records the character, and prints again when a case asks. */
static void
draw_record(int character)
{
	CHECK(drawn_length < sizeof(drawn));
	drawn[drawn_length++] = (char)character;
}

static void
draw_reenter(int character)
{
	draw_record(character);

	/* A character 'a' prints "N\n", and the 'N' prints once more: the third level. */
	if (reenter && character == 'a') {
		kernel_putc('N');
		kernel_putc('\n');
	} else if (reenter && character == 'N') {
		kernel_putc('Q');
	}
}

/*
 * The console as a board has it: a lock that the drawing takes, and a
 * second routine for the HAL's characters that does not take it again when
 * this CPU holds it.  The first one traps on a second take, as the real
 * lock does.
 */
static struct spinlock console_lock;
static char drawn_hal[4096];
static size_t drawn_hal_length;

static void
draw_locked(int character)
{
	take(&console_lock);
	draw_record(character);
	release(&console_lock);
}

static void
draw_hal_try(int character)
{
	if (console_lock.held.value != 0 && console_lock.owner_valid &&
	    console_lock.owner_cpu == test_cpu)
		return;
	CHECK(drawn_hal_length < sizeof(drawn_hal));
	drawn_hal[drawn_hal_length++] = (char)character;
}

/* Starts a case: an empty log, loud, with nothing published. */
static void
reset(void)
{
	memset(&klog_hal_pool, 0, sizeof(klog_hal_pool));
	memset(klog_hal_open, 0, sizeof(klog_hal_open));
	memset(klog_hal_depth, 0, sizeof(klog_hal_depth));
	kern_log_init();
	klog_quiet = 0;
	klog_held = 0;
	klog_debug_shown = 0;
	klog_debug_hidden_any = 0;
	klog_console_draw = NULL;
	klog_console_draw_hal = NULL;
	kernel_putc = NULL;
	test_cpu = 0;
	irq_enabled = 1;
	irq_disables = 0;
	drawn_length = 0;
	debug_length = 0;
	early_length = 0;
	progress_calls = 0;
	reenter = 0;
	memset(&console_lock, 0, sizeof(console_lock));
	drawn_hal_length = 0;
}

/* Prints a string the way the HAL does, a character at a time. */
static void
hal_print(const char *text)
{
	while (*text != '\0')
		kernel_putc((unsigned char)*text++);
}

/* Compares what a destination holds with the text. */
static int
same(const char *got, size_t length, const char *want)
{
	return length == strlen(want) && memcmp(got, want, length) == 0;
}

/* The ring as dmesg reads it. */
static char ring_text[2048];
static size_t ring_length;

static void
read_ring(void)
{
	uint64_t dropped;

	ring_length = kern_log_snapshot(ring_text, sizeof(ring_text), &dropped);
	CHECK(ring_length < sizeof(ring_text));
	ring_text[ring_length] = '\0';
}

/* The ring without a read of the log: what the lock's holders have appended. */
static int
ring_is(const char *want)
{
	size_t length;

	length = strlen(want);
	return klog_used == length && memcmp(klog_buffer + klog_oldest, want, length) == 0;
}

/* T1: the HAL's line, with the log loud. */
static void
test_hal_line_loud(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);
	CHECK(kernel_putc == kern_log_hal_putc);

	hal_print("X\n");
	read_ring();
	CHECK(same(ring_text, ring_length, "X\n"));
	CHECK(same(drawn, drawn_length, "X\n"));
	CHECK(debug_length == 0);
	CHECK(early_length == 0);
	CHECK(irq_enabled == 1);
}

/* T2: a record of the kernel, with the log loud. */
static void
test_kernel_record_loud(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	kern_logf("K\n");
	read_ring();
	CHECK(same(ring_text, ring_length, "K\n"));
	CHECK(same(drawn, drawn_length, "K\n"));
	CHECK(same(debug, debug_length, "K\n"));
	CHECK(progress_calls == 0);
}

/* T3: the HAL's line, with the log quiet. */
static void
test_hal_line_quiet(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);
	kern_log_set_quiet(1);

	hal_print("Q\n");
	read_ring();
	CHECK(same(ring_text, ring_length, "Q\n"));
	CHECK(same(debug, debug_length, "Q\n"));
	CHECK(drawn_length == 0);
}

/* T4: a CPU that holds the ring's lock prints without a trap or a wait. */
static void
test_holder_prints(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	/* This CPU is inside a record: it holds the lock. */
	take(&klog_lock);
	hal_print("N\n");
	CHECK(ring_is(""));
	CHECK(same(drawn, drawn_length, "N\n"));
	release(&klog_lock);

	/* The next record brings the line in first. */
	kern_logf("after\n");
	CHECK(ring_is("N\nafter\n"));
}

/* T5: a line that waits is read by a reader of the log. */
static void
test_reader_sees_waiting_line(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	/* Another CPU holds the lock for as long as the line is tried. */
	test_cpu = 1;
	take(&klog_lock);
	test_cpu = 0;
	hal_print("M\n");
	CHECK(ring_is(""));
	test_cpu = 1;
	release(&klog_lock);
	test_cpu = 0;

	read_ring();
	CHECK(same(ring_text, ring_length, "M\n"));
}

/* T6: the routine that only draws never records. */
static void
test_console_putc(void)
{
	reset();

	/* Before a routine is published the HAL's early console draws. */
	CHECK(kern_log_console_current() == NULL);
	kern_log_console_putc('e');
	CHECK(same(early, early_length, "e"));
	CHECK(ring_is(""));

	/* Afterwards the routine draws, and neither the ring nor the HAL's console sees it. */
	kern_log_console_publish(draw_record, NULL);
	CHECK(kern_log_console_current() == draw_record);
	kern_log_console_putc('d');
	kern_log_console_putc('\n');
	read_ring();
	CHECK(same(drawn, drawn_length, "d\n"));
	CHECK(ring_length == 0);
	CHECK(same(early, early_length, "e"));

	/* A missing routine is refused and changes nothing. */
	kern_log_console_publish(NULL, NULL);
	CHECK(kern_log_console_current() == draw_record);
}

/* T7: two CPUs print together and each line stays whole. */
static void
test_two_cpus(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	test_cpu = 0;
	kernel_putc('a');
	kernel_putc('b');
	test_cpu = 1;
	kernel_putc('x');
	kernel_putc('y');
	test_cpu = 0;
	kernel_putc('c');
	kernel_putc('\n');
	test_cpu = 1;
	kernel_putc('z');
	kernel_putc('\n');

	read_ring();
	CHECK(same(ring_text, ring_length, "abc\nxyz\n"));
}

/* T8: a print from inside the drawing has a line of its own, and a third level is lost. */
static void
test_reentry(void)
{
	reset();
	kern_log_console_publish(draw_reenter, NULL);
	reenter = 1;

	hal_print("a\n");

	/* The inner line completes first, then the outer one. */
	CHECK(klog_hal_depth[0] == 0);
	{
		uint64_t dropped;
		char text[64];
		size_t length;

		length = kern_log_snapshot(text, sizeof(text), &dropped);
		CHECK(length == 4);
		CHECK(memcmp(text, "N\na\n", 4) == 0);
		CHECK(dropped == 1);
	}
}

/* T9: the interrupt state is the same after a character as before it. */
static void
test_interrupts(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	irq_enabled = 0;
	kernel_putc('i');
	CHECK(irq_enabled == 0);
	irq_enabled = 1;
	kernel_putc('\n');
	CHECK(irq_enabled == 1);
	read_ring();
	CHECK(same(ring_text, ring_length, "i\n"));
}

/* T10: a record that must not wait brings the waiting lines in first, and is dropped while the ring is kept. */
static void
test_unblocked_record(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	/* Another CPU keeps the ring while the line and the record are tried. */
	test_cpu = 1;
	take(&klog_lock);
	test_cpu = 0;
	hal_print("W\n");
	CHECK(kern_log_write_unblocked("lost\n", 5) == EBUSY);
	CHECK(irq_enabled == 1);
	test_cpu = 1;
	release(&klog_lock);
	test_cpu = 0;
	CHECK(ring_is(""));

	/* With the ring free the waiting line comes first. */
	CHECK(kern_log_write_unblocked("u\n", 2) == 0);
	CHECK(ring_is("W\nu\n"));
	CHECK(irq_enabled == 1);
}

/* Counts the slots of the pool that hold a complete line. */
static unsigned
ready_slots(void)
{
	unsigned i;
	unsigned count;

	count = 0;
	for (i = 0; i < KLOG_HAL_SLOTS; i++) {
		if (klog_hal_pool.slots[i].state == KLOG_HAL_SLOT_READY)
			count++;
	}
	return count;
}

/* Leaves a complete line of the HAL in the pool: another CPU holds the ring while it is printed. */
static void
leave_waiting_line(const char *line)
{
	test_cpu = 1;
	take(&klog_lock);
	test_cpu = 0;
	hal_print(line);
	test_cpu = 1;
	release(&klog_lock);
	test_cpu = 0;
}

/* T11: a fatal stop's text with the lock free goes after the HAL's waiting lines. */
static void
test_fatal_record_drains(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	kern_logf("a\n");
	CHECK(ring_is("a\n"));
	leave_waiting_line("hal\n");
	CHECK(ring_is("a\n"));
	CHECK(ready_slots() == 1);

	kern_log_record_fatal("k\n");
	CHECK(ring_is("a\nhal\nk\n"));
	CHECK(ready_slots() == 0);
	CHECK(klog_lock.held.value == 0);
}

/* T12: a CPU that holds the ring's lock writes the text alone, and the lines wait. */
static void
test_fatal_record_holder(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	/* Another CPU holds the lock while the line is printed; then this CPU takes it. */
	leave_waiting_line("hal\n");
	CHECK(ready_slots() == 1);
	take(&klog_lock);

	kern_log_record_fatal("k\n");
	CHECK(ring_is("k\n"));
	CHECK(ready_slots() == 1);
	CHECK(klog_lock.held.value != 0);
	release(&klog_lock);
}

/* T13: a lock that another CPU keeps is given up after the bound, and the lines wait. */
static void
test_fatal_record_busy(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);

	leave_waiting_line("hal\n");
	CHECK(ready_slots() == 1);
	test_cpu = 1;
	take(&klog_lock);
	test_cpu = 0;

	kern_log_record_fatal("k\n");
	CHECK(ring_is("k\n"));
	CHECK(ready_slots() == 1);
	CHECK(klog_lock.held.value != 0);
	test_cpu = 1;
	release(&klog_lock);
	test_cpu = 0;
}

/* T14: the HAL's characters go to the routine for them, the kernel's records to the other. */
static void
test_hal_routine(void)
{
	reset();
	kern_log_console_publish(draw_record, draw_hal_try);
	CHECK(klog_console_draw_hal == draw_hal_try);

	hal_print("H\n");
	CHECK(same(drawn_hal, drawn_hal_length, "H\n"));
	CHECK(drawn_length == 0);

	kern_logf("K\n");
	CHECK(same(drawn, drawn_length, "K\n"));
	CHECK(same(drawn_hal, drawn_hal_length, "H\n"));
	kern_log_console_putc('c');
	CHECK(same(drawn, drawn_length, "K\nc"));

	/* Both reach the ring once. */
	read_ring();
	CHECK(same(ring_text, ring_length, "H\nK\n"));

	/* A quiet log draws neither, and keeps the HAL's characters on the debug console. */
	reset();
	kern_log_console_publish(draw_record, draw_hal_try);
	klog_quiet = 1;
	hal_print("Q\n");
	CHECK(drawn_length == 0 && drawn_hal_length == 0);
	CHECK(same(debug, debug_length, "Q\n"));
}

/* T15: without a routine for the HAL's characters the first one draws them. */
static void
test_hal_routine_missing(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);
	hal_print("H\n");
	CHECK(same(drawn, drawn_length, "H\n"));

	/* A second publication replaces the routine for the HAL's characters. */
	kern_log_console_publish(draw_record, draw_hal_try);
	hal_print("I\n");
	CHECK(same(drawn, drawn_length, "H\n"));
	CHECK(same(drawn_hal, drawn_hal_length, "I\n"));
	kern_log_console_publish(draw_record, NULL);
	hal_print("J\n");
	CHECK(same(drawn, drawn_length, "H\nJ\n"));
}

/* T16: the HAL prints on the CPU that is inside the console's lock (an NMI or a fault). */
static void
test_hal_in_console(void)
{
	reset();
	kern_log_console_publish(draw_locked, draw_hal_try);

	/* This CPU is drawing a record when the NMI comes in. */
	take(&console_lock);
	hal_print("amd64 NMI\n");
	CHECK(drawn_hal_length == 0);
	CHECK(drawn_length == 0);
	release(&console_lock);

	/* The line is in the ring, and the console is free again. */
	read_ring();
	CHECK(same(ring_text, ring_length, "amd64 NMI\n"));
	CHECK(console_lock.held.value == 0);

	/* Outside the console the characters are drawn. */
	hal_print("ok\n");
	CHECK(same(drawn_hal, drawn_hal_length, "ok\n"));
}

/* What a replay drew. */
static char replayed[4096];
static size_t replayed_length;

static void
replay_put(int character)
{
	CHECK(replayed_length < sizeof(replayed) - 1U);
	replayed[replayed_length++] = (char)character;
	replayed[replayed_length] = '\0';
}

/* Draws again with a fresh output; reports the number of bytes the call gave back. */
static size_t
replay(unsigned lines, size_t bytes)
{
	size_t result;

	replayed_length = 0;
	replayed[0] = '\0';
	result = kern_log_replay_fatal(replay_put, lines, bytes);
	CHECK(result == replayed_length);
	return result;
}

/* Puts text into the ring as the lock's holders do. */
static void
ring_put(const char *text)
{
	append_locked(text, strlen(text));
}

/* Another CPU takes the ring's lock and keeps it. */
static void
other_holds_ring(void)
{
	test_cpu = 1;
	take(&klog_lock);
	test_cpu = 0;
}

static void
other_gives_ring(void)
{
	test_cpu = 1;
	release(&klog_lock);
	test_cpu = 0;
}

/* Leaves a complete line in the pool while another CPU keeps the ring's lock (it is not released). */
static void
pool_line_kept(const char *line)
{
	other_holds_ring();
	hal_print(line);
}

/* R1-R6: the lines counted from the end of the ring, and cut by the bytes. */
static void
test_replay_lines(void)
{
	char line[16];
	unsigned number;
	unsigned count;

	/* R1: the last two lines, in order. */
	reset();
	ring_put("a\nb\nc\n");
	CHECK(replay(2, 2048) == 4);
	CHECK(same(replayed, replayed_length, "b\nc\n"));
	CHECK(ring_is("a\nb\nc\n"));
	CHECK(klog_lock.held.value == 0);

	/* R2: no lines, no routine, no bytes, an empty ring. */
	CHECK(replay(0, 2048) == 0);
	CHECK(replayed_length == 0);
	CHECK(kern_log_replay_fatal(NULL, 2, 2048) == 0);
	CHECK(replay(2, 0) == 0);
	CHECK(replayed_length == 0);
	reset();
	CHECK(replay(4, 2048) == 0);
	CHECK(klog_lock.held.value == 0);

	/* R3: more lines than there are. */
	reset();
	ring_put("a\nb\nc\n");
	CHECK(replay(9, 2048) == 6);
	CHECK(same(replayed, replayed_length, "a\nb\nc\n"));

	/* R4: a last line without its newline counts as one. */
	reset();
	ring_put("a\nb");
	CHECK(replay(1, 2048) == 1);
	CHECK(same(replayed, replayed_length, "b"));
	CHECK(replay(2, 2048) == 3);
	CHECK(same(replayed, replayed_length, "a\nb"));

	/* An empty line counts too. */
	reset();
	ring_put("a\n\nb\n");
	CHECK(replay(2, 2048) == 3);
	CHECK(same(replayed, replayed_length, "\nb\n"));

	/* R5: the bytes cut the oldest of the lines, in the middle of one. */
	reset();
	ring_put("aaaa\nbb\n");
	CHECK(replay(2, 5) == 5);
	CHECK(same(replayed, replayed_length, "a\nbb\n"));

	/* R6: the ring went round once; the last three lines are right and in order. */
	reset();
	count = (unsigned)((KLOG_CAPACITY + 100U) / 10U) + 1U;
	for (number = 0; number < count; number++) {
		snprintf(line, sizeof(line), "%09u\n", number);
		ring_put(line);
	}
	CHECK(klog_oldest != 0U && klog_used == KLOG_CAPACITY);
	CHECK(replay(3, 2048) == 30);
	snprintf(line, sizeof(line), "%09u\n", count - 3U);
	CHECK(memcmp(replayed, line, 10) == 0);
	snprintf(line, sizeof(line), "%09u\n", count - 2U);
	CHECK(memcmp(replayed + 10, line, 10) == 0);
	snprintf(line, sizeof(line), "%09u\n", count - 1U);
	CHECK(memcmp(replayed + 20, line, 10) == 0);
}

/* R7: the HAL's line that waits for the ring (a quiet boot) is the last one drawn. */
static void
test_replay_waiting_line(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);
	klog_quiet = 1;
	ring_put("a\n");
	leave_waiting_line("amd64 NMI cpu=0 reason=80\n");
	CHECK(ready_slots() == 1);
	CHECK(ring_is("a\n"));

	CHECK(replay(2, 2048) == 28);
	CHECK(same(replayed, replayed_length, "a\namd64 NMI cpu=0 reason=80\n"));

	/* R10: with the lock the line moved to the ring, which has nothing else new. */
	CHECK(ready_slots() == 0);
	CHECK(ring_is("a\namd64 NMI cpu=0 reason=80\n"));
	CHECK(klog_lock.held.value == 0);

	/* Nothing is drawn on the screen or the early console by the replay itself. */
	CHECK(drawn_length == 0);
}

/* R8: a CPU that holds the ring's lock draws without a trap, and keeps the lock and the lines. */
static void
test_replay_holder(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);
	ring_put("a\n");
	leave_waiting_line("hal\n");
	take(&klog_lock);

	CHECK(replay(2, 2048) == 6);
	CHECK(same(replayed, replayed_length, "a\nhal\n"));
	CHECK(klog_lock.held.value != 0 && klog_lock.owner_cpu == 0U);
	CHECK(ready_slots() == 1);
	CHECK(ring_is("a\n"));
	release(&klog_lock);
}

/* R9 and R11: another CPU keeps the lock; the ring is read after the bound, the waiting lines are drawn after it and stay. */
static void
test_replay_busy(void)
{
	/* R9: it ends, and draws the ring. */
	reset();
	kern_log_console_publish(draw_record, NULL);
	ring_put("a\nb\n");
	other_holds_ring();
	CHECK(replay(2, 2048) == 4);
	CHECK(same(replayed, replayed_length, "a\nb\n"));
	CHECK(klog_lock.held.value != 0);
	other_gives_ring();

	/* R11: a waiting line is drawn after the ring's, and is left in its slot. */
	reset();
	kern_log_console_publish(draw_record, NULL);
	ring_put("a\nb\n");
	pool_line_kept("amd64 NMI cpu=1 reason=80\n");
	CHECK(ready_slots() == 1);
	CHECK(replay(2, 2048) == 28);
	CHECK(same(replayed, replayed_length, "b\namd64 NMI cpu=1 reason=80\n"));
	CHECK(ready_slots() == 1);
	CHECK(ring_is("a\nb\n"));
	CHECK(replay(1, 2048) == 26);
	CHECK(same(replayed, replayed_length, "amd64 NMI cpu=1 reason=80\n"));
	CHECK(ready_slots() == 1);
	CHECK(ring_is("a\nb\n"));

	/* The bytes reach into the waiting line when they are fewer than it. */
	CHECK(replay(2, 6) == 6);
	CHECK(same(replayed, replayed_length, "on=80\n"));
	CHECK(ring_is("a\nb\n"));
	other_gives_ring();

	/* Two waiting lines come in the order they were completed. */
	reset();
	kern_log_console_publish(draw_record, NULL);
	ring_put("a\n");
	pool_line_kept("first\n");
	hal_print("second\n");
	CHECK(ready_slots() == 2);
	CHECK(replay(3, 2048) == 15);
	CHECK(same(replayed, replayed_length, "a\nfirst\nsecond\n"));
	CHECK(replay(2, 2048) == 13);
	CHECK(same(replayed, replayed_length, "first\nsecond\n"));
	CHECK(ready_slots() == 2);
	other_gives_ring();

	/* The order is the sequence's, also after it wrapped, and not the slots'. */
	reset();
	kern_log_console_publish(draw_record, NULL);
	other_holds_ring();
	klog_hal_pool.slots[5].sequence = 0xfffffffeU;
	klog_hal_pool.slots[5].used = 6;
	memcpy(klog_hal_pool.slots[5].text, "first\n", 6);
	klog_hal_pool.slots[5].state = KLOG_HAL_SLOT_READY;
	klog_hal_pool.slots[7].sequence = 0xffffffffU;
	klog_hal_pool.slots[7].used = 4;
	memcpy(klog_hal_pool.slots[7].text, "mid\n", 4);
	klog_hal_pool.slots[7].state = KLOG_HAL_SLOT_READY;
	klog_hal_pool.slots[2].sequence = 1U;
	klog_hal_pool.slots[2].used = 5;
	memcpy(klog_hal_pool.slots[2].text, "last\n", 5);
	klog_hal_pool.slots[2].state = KLOG_HAL_SLOT_READY;
	CHECK(replay(3, 2048) == 15);
	CHECK(same(replayed, replayed_length, "first\nmid\nlast\n"));
	CHECK(replay(2, 2048) == 9);
	CHECK(same(replayed, replayed_length, "mid\nlast\n"));
	CHECK(ready_slots() == 3);
	other_gives_ring();
}

/* H1: the HAL's line while the log is held. */
static void
test_hal_line_held(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);
	(void)kern_log_hold_console(1);

	hal_print("H\n");
	read_ring();
	CHECK(same(ring_text, ring_length, "H\n"));
#ifdef KERN_TEST_KLOG_HELD
	CHECK(drawn_length == 0);
	CHECK(debug_length == 0);
	CHECK(kern_log_debug_hidden() == 1);

	/* A stop draws it again from the ring. */
	CHECK(replay(1, 2048) == 2);
	CHECK(same(replayed, replayed_length, "H\n"));
#else
	/* A HAL whose stops never reach the kernel keeps its text on the screen. */
	CHECK(same(drawn, drawn_length, "H\n"));
	CHECK(kern_log_debug_hidden() == 0);
#endif
}

/* H2: a held log draws the HAL's line when the class hal or every class is named. */
static void
test_hal_line_held_named(void)
{
	reset();
	kern_log_console_publish(draw_record, NULL);
	kern_log_debug_configure("hal", 3, 0);
	(void)kern_log_hold_console(1);
	hal_print("H\n");
	CHECK(same(drawn, drawn_length, "H\n"));

	reset();
	kern_log_console_publish(draw_record, NULL);
	kern_log_debug_configure(NULL, 0, 1);
	(void)kern_log_hold_console(1);
	hal_print("A\n");
	kern_logf("K\n");
	CHECK(same(drawn, drawn_length, "A\nK\n"));

	/* Quiet as well: the character goes to the debug console only, as before. */
	reset();
	kern_log_console_publish(draw_record, NULL);
	kern_log_set_quiet(1);
	(void)kern_log_hold_console(1);
	hal_print("Q\n");
	CHECK(drawn_length == 0);
	CHECK(same(debug, debug_length, "Q\n"));
}

int
main(void)
{
	test_hal_line_loud();
	test_kernel_record_loud();
	test_hal_line_quiet();
	test_holder_prints();
	test_reader_sees_waiting_line();
	test_console_putc();
	test_two_cpus();
	test_reentry();
	test_interrupts();
	test_unblocked_record();
	test_fatal_record_drains();
	test_fatal_record_holder();
	test_fatal_record_busy();
	test_hal_routine();
	test_hal_routine_missing();
	test_hal_in_console();
	test_replay_lines();
	test_replay_waiting_line();
	test_replay_holder();
	test_replay_busy();
	test_hal_line_held();
	test_hal_line_held_named();
	printf("klog-hal-putc-host-test: PASS\n");
	return 0;
}

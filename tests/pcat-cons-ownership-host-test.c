/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the x86_64 early console's output ownership.
 *
 * It links the real src/hal/x86_64/bsp-pcat/cons.c, built with
 * -DKERN_CONSOLE_OUTPUT_TEST, and drives it from two threads that stand for
 * two CPUs (pcat_console_output_test_set_cpu).  One case per process:
 *
 *   pcat-cons-ownership-host-test T1 .. T17
 *
 * tests/pcat-cons-ownership-host-test.sh builds it, runs every case in a
 * process of its own under timeout, and runs the static checks of the call
 * sites.  The cases:
 *
 *   T1  a CPU that holds the console abandons it and stops; another CPU gets
 *       the console at once (no fatal mark needed)
 *   T2  a CPU holds the console and keeps running, never releasing; with the
 *       fatal mark set another CPU gets through after the bound, gets an
 *       unowned token, a nested begin does not wait again (the clock is not
 *       read), every end is harmless, and the state is the owner's until it
 *       releases, then 0
 *   T3  without the fatal mark another CPU waits until the owner releases
 *       and then owns the console (output stays serialized)
 *   T4  an abandon by a CPU that does not hold the console changes nothing
 *   T5  recursion on one CPU is as before; abandon clears every level
 *
 * The reveal of a quiet boot's early console by a fatal report (T6..T8):
 *
 *   T6  suspended over a framebuffer: pcat_cons_output_fatal() stops the
 *       splash once, clears the pixels, draws the last 22 lines of the early
 *       log, leaves the log as it was, and a second report does nothing
 *   T7  after the kernel published its console nothing is revealed
 *   T8  a log that lost characters is not drawn, the screen is still cleared
 *
 * The HAL's diagnostic lines (T9, T10):
 *
 *   T9  a line of the class hal is kept in the early log and not drawn when
 *       the boot parameters do not name the class
 *   T10 the same line is kept and drawn when they do
 *
 * The text area's place (T11):
 *
 *   T11 over a screen larger than the 640x480 text area the console draws
 *       from the top left corner and leaves the rest of the screen alone
 *
 * The screen the early console hands to the kernel's console (T12..T17):
 *
 *   T12 after "AB\nCD\nEF\n" the record describes the framebuffer and holds
 *       the cells and the cursor, with an even sequence
 *   T13 the sequence is odd while the output is owned, at any depth, and
 *       even again after the outermost release (also after an abandon, a
 *       recursion that found it even, and a write that changed it)
 *   T14 a suspended console is not drawn
 *   T15 a released framebuffer is not drawn
 *   T16 after 35 lines the cells hold the last 29 and an empty row
 *   T17 a framebuffer too small for the console describes nothing and the
 *       console goes on over VGA text memory
 *
 * The functions the fix adds are weak references, so the same test source
 * builds against a cons.c without them (the unfixed one): T1 and T2 then
 * report FAIL because the second CPU never gets the console.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "drivers/platform/pcat/graphics/early-screen.h"

uint64_t pcat_cons_output_begin(void);
void pcat_cons_output_end(uint64_t);
void pcat_console_output_test_set_cpu(uint32_t);

/* Added by the fix; absent in the unfixed cons.c. */
extern void pcat_cons_output_abandon(void) __attribute__((weak));
extern void pcat_cons_output_fatal(void) __attribute__((weak));
extern void pcat_console_output_test_clock(uint64_t, uint64_t) __attribute__((weak));
extern uint32_t pcat_console_output_test_clock_reads(void) __attribute__((weak));
extern uint64_t pcat_console_output_test_raw_state(uint32_t *, uint32_t *) __attribute__((weak));

extern void pcat_console_output_test_reset(uint32_t *, size_t) __attribute__((weak));
extern void pcat_console_output_test_reset_screen(uint32_t *, unsigned, unsigned) __attribute__((weak));
extern void pcat_console_output_test_suspend(void) __attribute__((weak));
extern void pcat_console_output_test_debug_shown(int) __attribute__((weak));
void pcat_cons_early_debug(const char *text, unsigned length);
extern int pcat_console_output_test_suspended(void) __attribute__((weak));
extern uint16_t pcat_console_output_test_cell(unsigned, unsigned) __attribute__((weak));
const char *pcat_cons_early_log(const uint32_t **lost);
void hal_putc(int character);
extern const struct pcat_early_screen *pcat_console_output_test_early_screen(void) __attribute__((weak));
extern void pcat_console_output_test_set_sequence(uint32_t) __attribute__((weak));
void pcat_cons_framebuffer_release(void);

/* Stubs for what cons.c calls outside itself. */
const unsigned char drv_pcat_vgafont16[256 * 16];
void asm_outb(unsigned p, unsigned v) { (void)p; (void)v; }
void drv_pcat_splash_step(void) {}
void drv_pcat_splash_start(void) {}
static unsigned splash_stops;
void drv_pcat_splash_stop(void) { splash_stops++; }
void *kernel_putc;
const void *bsp_boot_framebuffer(void) { return 0; }
void *hal_get_arch_handoff(void) { return 0; }
void hal_irq_mask(unsigned i) { (void)i; }
void hal_atomic_relax(void) { __builtin_ia32_pause(); }

#define WAIT_TSC	(1ULL << 32)
#define TOKEN_UNOWNED	2U

static volatile int b_owns;
static volatile int b_go;
static volatile int b_released;
static volatile int a_done;
static volatile int a_unowned;
static volatile int a_after_release;
static int failures;

#define CHECK(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("FAIL %s: ", name); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			failures++; \
		} \
	} while (0)

static uint64_t
raw_state(uint32_t *fatal, uint32_t *lockless)
{
	if (fatal != NULL)
		*fatal = 0;
	if (lockless != NULL)
		*lockless = 0;
	if (pcat_console_output_test_raw_state == NULL)
		return ~0ULL;
	return pcat_console_output_test_raw_state(fatal, lockless);
}

static uint32_t
clock_reads(void)
{
	if (pcat_console_output_test_clock_reads == NULL)
		return 0;
	return pcat_console_output_test_clock_reads();
}

static void
set_clock(uint64_t start, uint64_t step)
{
	if (pcat_console_output_test_clock != NULL)
		pcat_console_output_test_clock(start, step);
}

static void
abandon(void)
{
	if (pcat_cons_output_abandon != NULL)
		pcat_cons_output_abandon();
}

static void
mark_fatal(void)
{
	if (pcat_cons_output_fatal != NULL)
		pcat_cons_output_fatal();
}

/* Waits up to ms milliseconds for *flag; reports whether it became set. */
static int
wait_flag(volatile int *flag, int ms)
{
	int i;

	for (i = 0; i < ms && !*flag; i++)
		usleep(1000);
	return *flag != 0;
}

static unsigned mode;

#define FB_WIDTH	640U
#define FB_HEIGHT	480U
#define FB_PIXELS	(FB_WIDTH * FB_HEIGHT)
#define TEST_FILL	0x00ffffffU

static uint32_t fb_pixels[FB_PIXELS];

/* Puts a quiet boot's early console over the simulated framebuffer. */
static int
quiet_setup(const char *name)
{
	size_t i;

	if (pcat_console_output_test_reset == NULL ||
	    pcat_console_output_test_suspend == NULL ||
	    pcat_console_output_test_suspended == NULL ||
	    pcat_console_output_test_cell == NULL) {
		printf("FAIL %s: cons.c has no reveal fixture\n", name);
		return 0;
	}
	pcat_console_output_test_set_cpu(0);
	pcat_console_output_test_reset(fb_pixels, FB_PIXELS);
	for (i = 0; i < FB_PIXELS; i++)
		fb_pixels[i] = TEST_FILL;
	pcat_console_output_test_suspend();
	return 1;
}

static unsigned
count_pixels(uint32_t value)
{
	unsigned n = 0;
	size_t i;

	for (i = 0; i < FB_PIXELS; i++)
		if (fb_pixels[i] == value)
			n++;
	return n;
}

/* Writes the lines "L00".."L(n-1)", each ending in a newline. */
static void
put_lines(unsigned n)
{
	unsigned i;
	char line[8];
	const char *p;

	for (i = 0; i < n; i++) {
		snprintf(line, sizeof(line), "L%02u\n", i);
		for (p = line; *p != '\0'; p++)
			hal_putc((unsigned char)*p);
	}
}

/* The cell of a character in the default attribute. */
static uint16_t
cell_of(char c)
{
	return (uint16_t)((unsigned char)c | (0x07U << 8));
}

/* The owning CPU of every case. */
static void *
cpu_b(void *arg)
{
	uint64_t t;
	uint64_t n;

	(void)arg;
	pcat_console_output_test_set_cpu(1);
	t = pcat_cons_output_begin();
	n = pcat_cons_output_begin();	/* depth 2: inside hal_printf inside hal_fatal */
	b_owns = 1;
	if (mode == 1) {
		/* hal_cpu_park: gives up the console and stops. */
		abandon();
		for (;;)
			pause();
	}
	if (mode == 2 || mode == 3 || mode == 4) {
		/* Keeps the console until told, then releases it. */
		while (!b_go)
			usleep(1000);
		b_released = 1;
		pcat_cons_output_end(n);
		pcat_cons_output_end(t);
		for (;;)
			pause();
	}
	return NULL;
}

/* The other CPU: asks for the console the way hal_fatal does. */
static void *
cpu_a(void *arg)
{
	uint64_t t;
	uint64_t n;

	(void)arg;
	pcat_console_output_test_set_cpu(0);
	t = pcat_cons_output_begin();
	a_unowned = (t & TOKEN_UNOWNED) != 0;
	a_after_release = b_released;
	n = pcat_cons_output_begin();	/* hal_printf inside the report */
	pcat_cons_output_end(n);
	pcat_cons_output_end(t);
	a_done = 1;
	return NULL;
}

static pthread_t thread_a;
static pthread_t thread_b;

static void
start_b(unsigned m)
{
	mode = m;
	pthread_create(&thread_b, NULL, cpu_b, NULL);
	if (!wait_flag(&b_owns, 3000)) {
		printf("FAIL: B never took the console\n");
		exit(1);
	}
}

static void
start_a(void)
{
	pthread_create(&thread_a, NULL, cpu_a, NULL);
}

static void
t1(const char *name)
{
	uint32_t f;
	uint32_t l;
	uint64_t s;

	/* B owns at depth 2, abandons and stops; A asks without any fatal mark. */
	start_b(1);
	start_a();
	CHECK(wait_flag(&a_done, 3000), "A did not get the console after B abandoned it (hang)");
	if (a_done) {
		s = raw_state(&f, &l);
		CHECK(!a_unowned, "A got an unowned token without any wait");
		CHECK(s == 0 || s == ~0ULL, "state %llx after A ended", (unsigned long long)s);
		CHECK(f == 0 && l == 0, "marks set (fatal=%u lockless=%u) though no fatal report ran", f, l);
	}
}

static void
t2(const char *name)
{
	uint32_t f;
	uint32_t l;
	uint32_t reads;
	uint64_t s;
	uint64_t t;
	uint64_t n;

	/* B owns at depth 2 and keeps running; A is a fatal report. */
	set_clock(0, WAIT_TSC / 4);
	start_b(2);
	mark_fatal();
	start_a();
	CHECK(wait_flag(&a_done, 3000), "A did not get through the bounded wait (hang)");
	if (!a_done)
		return;
	CHECK(a_unowned, "A's token was not unowned");
	reads = clock_reads();
	CHECK(reads >= 2, "the bound was not measured by the clock (%u reads)", reads);
	s = raw_state(&f, &l);
	CHECK(f == 1 && l == 1, "fatal=%u lockless=%u, expected both set", f, l);
	CHECK(s == ((1ULL << 32) | 2U) || s == ~0ULL,
	    "ownership was taken or changed (state %llx)", (unsigned long long)s);

	/* An output after the bound ran out does not wait or read the clock again. */
	pcat_console_output_test_set_cpu(0);
	t = pcat_cons_output_begin();
	n = pcat_cons_output_begin();
	CHECK((t & TOKEN_UNOWNED) != 0 && (n & TOKEN_UNOWNED) != 0, "later begin owned");
	CHECK(clock_reads() == reads, "a later begin read the clock (%u -> %u)", reads, clock_reads());
	pcat_cons_output_end(n);
	pcat_cons_output_end(t);
	s = raw_state(NULL, NULL);
	CHECK(s == ((1ULL << 32) | 2U) || s == ~0ULL,
	    "state changed by an unowned end (%llx)", (unsigned long long)s);

	/* The owner releases after all: no trap, state 0, marks stay. */
	b_go = 1;
	usleep(100000);
	s = raw_state(&f, &l);
	CHECK(b_released, "B did not release");
	CHECK(s == 0 || s == ~0ULL, "state %llx after the owner released", (unsigned long long)s);
	CHECK(f == 1 && l == 1, "marks were cleared");

	/* A free console is owned again, not skipped. */
	t = pcat_cons_output_begin();
	CHECK((t & TOKEN_UNOWNED) == 0, "a free console gave an unowned token");
	pcat_cons_output_end(t);
	s = raw_state(NULL, NULL);
	CHECK(s == 0 || s == ~0ULL, "state %llx at the end", (unsigned long long)s);
}

static void
t3(const char *name)
{
	/* A would end at once if the wait were bounded; the clock says it is long over. */
	set_clock(0, WAIT_TSC);
	start_b(3);
	start_a();
	usleep(300000);
	CHECK(!a_done, "A went on while B owned the console and no fatal report ran");
	CHECK(clock_reads() == 0, "the wait read the clock without a fatal mark (%u)", clock_reads());
	b_go = 1;
	CHECK(wait_flag(&a_done, 3000), "A did not get the console after B released it");
	CHECK(a_after_release, "A got the console before B released it");
	CHECK(!a_unowned, "A's token was unowned");
	CHECK(raw_state(NULL, NULL) == 0 || raw_state(NULL, NULL) == ~0ULL, "state not 0 at the end");
}

static void
t4(const char *name)
{
	uint64_t t;
	uint64_t before;
	uint64_t after;

	/* B owns; A's abandon changes nothing and B's end still works. */
	start_b(4);
	pcat_console_output_test_set_cpu(0);
	before = raw_state(NULL, NULL);
	abandon();
	after = raw_state(NULL, NULL);
	CHECK(before == after, "a CPU that does not own abandoned (%llx -> %llx)",
	    (unsigned long long)before, (unsigned long long)after);
	CHECK(before == ((1ULL << 32) | 2U) || before == ~0ULL, "state %llx, expected B at depth 2",
	    (unsigned long long)before);
	b_go = 1;
	usleep(100000);
	after = raw_state(NULL, NULL);
	CHECK(after == 0 || after == ~0ULL, "state %llx after B ended", (unsigned long long)after);

	/* Nobody owns: abandon is a no-op too. */
	abandon();
	after = raw_state(NULL, NULL);
	CHECK(after == 0 || after == ~0ULL, "abandon of a free console left %llx", (unsigned long long)after);
	t = pcat_cons_output_begin();
	pcat_cons_output_end(t);
}

static void
t5(const char *name)
{
	uint64_t t1v;
	uint64_t t2v;
	uint64_t t3v;
	uint64_t s;

	pcat_console_output_test_set_cpu(0);
	set_clock(0, WAIT_TSC);
	mark_fatal();
	t1v = pcat_cons_output_begin();
	t2v = pcat_cons_output_begin();
	t3v = pcat_cons_output_begin();
	s = raw_state(NULL, NULL);
	CHECK(s == 3U || s == ~0ULL, "depth after three begins: %llx", (unsigned long long)s);
	CHECK(((t1v | t2v | t3v) & TOKEN_UNOWNED) == 0, "an own recursion gave an unowned token");
	CHECK(clock_reads() == 0, "an own recursion read the clock");
	pcat_cons_output_end(t3v);
	s = raw_state(NULL, NULL);
	CHECK(s == 2U || s == ~0ULL, "depth after one end: %llx", (unsigned long long)s);
	pcat_cons_output_end(t2v);
	pcat_cons_output_end(t1v);
	s = raw_state(NULL, NULL);
	CHECK(s == 0 || s == ~0ULL, "state %llx after all ends", (unsigned long long)s);

	/* Abandon clears every level at once. */
	t1v = pcat_cons_output_begin();
	t2v = pcat_cons_output_begin();
	abandon();
	s = raw_state(NULL, NULL);
	CHECK(pcat_cons_output_abandon == NULL || s == 0, "abandon left %llx", (unsigned long long)s);
	(void)t1v;
	(void)t2v;
}

static void
t6(const char *name)
{
	const uint32_t *lost;
	const char *log;
	unsigned used_before;
	unsigned row;
	unsigned empty_before;
	char want[8];
	uint16_t blank_cell;

	if (!quiet_setup(name)) {
		failures++;
		return;
	}
	blank_cell = pcat_console_output_test_cell(0, 0);

	/* Forty lines go to the log only: the screen stays logo-like. */
	put_lines(40);
	log = pcat_cons_early_log(&lost);
	used_before = (unsigned)strlen(log);
	CHECK(used_before == 160, "early log has %u bytes, want 160", used_before);
	CHECK(count_pixels(TEST_FILL) == FB_PIXELS, "a suspended console drew");
	CHECK(pcat_console_output_test_cell(0, 0) == blank_cell, "a suspended console left a cell");
	CHECK(pcat_console_output_test_suspended() == 1, "not suspended at the start");

	/* The fatal report reveals it. */
	splash_stops = 0;
	pcat_cons_output_fatal();
	CHECK(pcat_console_output_test_suspended() == 0, "still suspended after the fatal mark");
	CHECK(splash_stops == 1, "splash stopped %u times, want 1", splash_stops);
	CHECK(count_pixels(TEST_FILL) == 0, "the logo was not cleared (%u pixels left)", count_pixels(TEST_FILL));
	CHECK(count_pixels(0) > 0, "no pixel was cleared");

	/* The last 22 of the 40 lines (L18..L39) are on rows 0..21. */
	for (row = 0; row < 22; row++) {
		snprintf(want, sizeof(want), "L%02u", 18 + row);
		CHECK(pcat_console_output_test_cell(row, 0) == cell_of(want[0]) &&
		    pcat_console_output_test_cell(row, 1) == cell_of(want[1]) &&
		    pcat_console_output_test_cell(row, 2) == cell_of(want[2]),
		    "row %u does not show %s", row, want);
	}
	CHECK(pcat_console_output_test_cell(22, 0) == blank_cell, "row 22 has text");

	/* The redraw is not recorded again. */
	log = pcat_cons_early_log(&lost);
	CHECK((unsigned)strlen(log) == used_before, "early log grew from %u to %u", used_before, (unsigned)strlen(log));
	CHECK(*lost == 0, "early log lost %u", *lost);

	/* A second report does nothing: no second stop, nothing is cleared again. */
	empty_before = count_pixels(0);
	fb_pixels[0] = TEST_FILL;
	pcat_cons_output_fatal();
	CHECK(splash_stops == 1, "second report stopped the splash again (%u)", splash_stops);
	CHECK(fb_pixels[0] == TEST_FILL, "second report cleared the screen again");
	CHECK(count_pixels(0) == empty_before - 1, "second report changed the screen");
}

static void
t7(const char *name)
{
	if (!quiet_setup(name)) {
		failures++;
		return;
	}
	put_lines(5);

	/* The kernel published its console: its text layer owns the screen. */
	kernel_putc = (void *)(uintptr_t)1;
	splash_stops = 0;
	pcat_cons_output_fatal();
	CHECK(pcat_console_output_test_suspended() == 1, "revealed after the kernel's console was published");
	CHECK(splash_stops == 0, "stopped the splash after the kernel's console was published");
	CHECK(count_pixels(TEST_FILL) == FB_PIXELS, "touched the screen after the kernel's console was published");
	kernel_putc = NULL;
}

static void
t8(const char *name)
{
	const uint32_t *lost;
	unsigned i;
	unsigned row;
	unsigned column;

	if (!quiet_setup(name)) {
		failures++;
		return;
	}

	/* More than the log keeps: its tail is not the latest text. */
	for (i = 0; i < 17000; i++)
		hal_putc('x');
	(void)pcat_cons_early_log(&lost);
	CHECK(*lost != 0, "the log did not overflow");
	splash_stops = 0;
	pcat_cons_output_fatal();
	CHECK(pcat_console_output_test_suspended() == 0, "still suspended");
	CHECK(splash_stops == 1, "splash stopped %u times, want 1", splash_stops);
	CHECK(count_pixels(TEST_FILL) == 0, "the logo was not cleared");
	/* Only the cursor cell (8x16 pixels) is lit on a blank console. */
	CHECK(count_pixels(0) >= FB_PIXELS - 128U, "the screen is not blank (%u blank pixels)", count_pixels(0));
	for (row = 0; row < 30; row++)
		for (column = 0; column < 80; column++)
			if ((pcat_console_output_test_cell(row, column) & 0xffU) == 'x') {
				CHECK(0, "a lost log was drawn at %u,%u", row, column);
				return;
			}
}

/* Sets up a loud console over the simulated framebuffer and returns the blank cell. */
static int
loud_setup(const char *name)
{
	if (pcat_console_output_test_reset == NULL ||
	    pcat_console_output_test_debug_shown == NULL ||
	    pcat_console_output_test_cell == NULL) {
		printf("FAIL %s: cons.c has no early debug fixture\n", name);
		return 0;
	}
	pcat_console_output_test_set_cpu(0);
	pcat_console_output_test_reset(fb_pixels, FB_PIXELS);
	return 1;
}

static void
t9(const char *name)
{
	static const char line[] = "hal: hidden\n";
	const uint32_t *lost;
	const char *log;
	uint16_t blank_cell;

	if (!loud_setup(name)) {
		failures++;
		return;
	}
	blank_cell = pcat_console_output_test_cell(0, 0);

	/* A diagnostic line of a loud console that the parameters do not ask for is kept, not drawn. */
	pcat_console_output_test_debug_shown(0);
	pcat_cons_early_debug(line, (unsigned)strlen(line));
	log = pcat_cons_early_log(&lost);
	CHECK(strcmp(log, line) == 0, "the early log has '%s'", log);
	CHECK(pcat_console_output_test_cell(0, 0) == blank_cell, "a hidden line was drawn");
}

static void
t10(const char *name)
{
	static const char line[] = "hal: shown\n";
	const uint32_t *lost;
	const char *log;

	if (!loud_setup(name)) {
		failures++;
		return;
	}

	/* The same line is kept and drawn when the parameters name the class. */
	pcat_console_output_test_debug_shown(1);
	pcat_cons_early_debug(line, (unsigned)strlen(line));
	log = pcat_cons_early_log(&lost);
	CHECK(strcmp(log, line) == 0, "the early log has '%s'", log);
	CHECK((pcat_console_output_test_cell(0, 0) & 0xffU) == 'h', "a shown line was not drawn");
	CHECK((pcat_console_output_test_cell(0, 5) & 0xffU) == 's', "a shown line was drawn wrong");
}

#define SCREEN_WIDTH	800U
#define SCREEN_HEIGHT	600U

static uint32_t screen_pixels[SCREEN_WIDTH * SCREEN_HEIGHT];

static void
t11(const char *name)
{
	unsigned x;
	unsigned y;
	unsigned outside;
	unsigned drawn_inside;

	if (pcat_console_output_test_reset_screen == NULL) {
		printf("FAIL %s: cons.c has no screen fixture\n", name);
		failures++;
		return;
	}
	pcat_console_output_test_set_cpu(0);
	for (x = 0; x < SCREEN_WIDTH * SCREEN_HEIGHT; x++)
		screen_pixels[x] = TEST_FILL;
	pcat_console_output_test_reset_screen(screen_pixels, SCREEN_WIDTH, SCREEN_HEIGHT);
	hal_putc('A');

	/* The text area is the top left 640x480: cleared to black, the rest untouched. */
	outside = 0;
	drawn_inside = 0;
	for (y = 0; y < SCREEN_HEIGHT; y++) {
		for (x = 0; x < SCREEN_WIDTH; x++) {
			if (x < FB_WIDTH && y < FB_HEIGHT) {
				if (screen_pixels[y * SCREEN_WIDTH + x] != TEST_FILL)
					drawn_inside++;
			} else if (screen_pixels[y * SCREEN_WIDTH + x] != TEST_FILL) {
				outside++;
			}
		}
	}
	CHECK(screen_pixels[0] != TEST_FILL, "the first pixel of the screen was not drawn");
	CHECK(drawn_inside == FB_PIXELS, "%u of %u pixels of the text area were drawn", drawn_inside, FB_PIXELS);
	CHECK(outside == 0, "%u pixels outside the text area were drawn", outside);
	CHECK((pcat_console_output_test_cell(0, 0) & 0xffU) == 'A', "the character is not in the first cell");
}

#define BIG_WIDTH	1920U
#define BIG_HEIGHT	1080U

static uint32_t big_pixels[BIG_WIDTH * BIG_HEIGHT];

/* Reports the record's sequence, read as the kernel's reader reads it. */
static uint32_t
record_sequence(const struct pcat_early_screen *record)
{
	return __atomic_load_n(&record->sequence, __ATOMIC_ACQUIRE);
}

/* Reports the cell the record holds, or 0xffff for a place outside it. */
static uint16_t
record_cell(const struct pcat_early_screen *record, unsigned row, unsigned column)
{
	if (row >= PCAT_EARLY_SCREEN_ROWS || column >= PCAT_EARLY_SCREEN_COLUMNS)
		return 0xffffU;
	return record->cells[row * PCAT_EARLY_SCREEN_COLUMNS + column];
}

/* Puts the console over a simulated framebuffer of the given size and returns the record. */
static const struct pcat_early_screen *
screen_setup(const char *name, uint32_t *pixels, unsigned width, unsigned height)
{
	if (pcat_console_output_test_reset_screen == NULL ||
	    pcat_console_output_test_early_screen == NULL ||
	    pcat_console_output_test_set_sequence == NULL) {
		printf("FAIL %s: cons.c has no early screen fixture\n", name);
		failures++;
		return NULL;
	}
	pcat_console_output_test_set_cpu(0);
	pcat_console_output_test_reset_screen(pixels, width, height);
	return pcat_console_output_test_early_screen();
}

static void
t12(const char *name)
{
	const struct pcat_early_screen *record;
	const char *text;

	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	if (record == NULL)
		return;
	for (text = "AB\nCD\nEF\n"; *text != '\0'; text++)
		hal_putc(*text);

	CHECK(record->version == PCAT_EARLY_SCREEN_VERSION, "version %u", record->version);
	CHECK(record->drawn == 1U, "drawn %u", record->drawn);
	CHECK((record_sequence(record) & 1U) == 0U, "sequence %u is odd", record_sequence(record));
	CHECK(record->origin_x == 0U && record->origin_y == 0U, "origin %u,%u", record->origin_x, record->origin_y);
	CHECK(record->width == BIG_WIDTH, "width %u", record->width);
	CHECK(record->height == BIG_HEIGHT, "height %u", record->height);
	CHECK(record->stride == BIG_WIDTH, "stride %u", record->stride);
	CHECK(record->rgbx == 0U, "rgbx %u", record->rgbx);
	CHECK(record_cell(record, 0, 0) == (0x0700U | 'A'), "cell 0,0 is 0x%04x", record_cell(record, 0, 0));
	CHECK(record_cell(record, 0, 1) == (0x0700U | 'B'), "cell 0,1 is 0x%04x", record_cell(record, 0, 1));
	CHECK(record_cell(record, 1, 0) == (0x0700U | 'C'), "cell 1,0 is 0x%04x", record_cell(record, 1, 0));
	CHECK(record_cell(record, 2, 1) == (0x0700U | 'F'), "cell 2,1 is 0x%04x", record_cell(record, 2, 1));
	CHECK(record_cell(record, 3, 0) == 0x0720U, "cell 3,0 is 0x%04x", record_cell(record, 3, 0));
	CHECK(record->cursor_row == 3U, "cursor row %u", record->cursor_row);
	CHECK(record->cursor_column == 0U, "cursor column %u", record->cursor_column);
}

static void
t13(const char *name)
{
	const struct pcat_early_screen *record;
	uint64_t outer;
	uint64_t inner;
	uint32_t start;

	record = screen_setup(name, fb_pixels, FB_WIDTH, FB_HEIGHT);
	if (record == NULL)
		return;

	/* 1: two levels; the sequence is odd until the outermost end, which makes it the start plus two. */
	start = record_sequence(record);
	CHECK((start & 1U) == 0U, "1: start %u is odd", start);
	outer = pcat_cons_output_begin();
	CHECK((record_sequence(record) & 1U) == 1U, "1: after begin %u", record_sequence(record));
	inner = pcat_cons_output_begin();
	CHECK((record_sequence(record) & 1U) == 1U, "1: after nested begin %u", record_sequence(record));
	pcat_cons_output_end(inner);
	CHECK((record_sequence(record) & 1U) == 1U, "1: after nested end %u", record_sequence(record));
	pcat_cons_output_end(outer);
	CHECK(record_sequence(record) == start + 2U, "1: after end %u, want %u", record_sequence(record), start + 2U);

	/* 2: a recursion that finds the sequence even makes it odd again. */
	outer = pcat_cons_output_begin();
	pcat_console_output_test_set_sequence(100U);
	inner = pcat_cons_output_begin();
	CHECK(record_sequence(record) == 101U, "2: after nested begin %u", record_sequence(record));
	pcat_cons_output_end(inner);
	pcat_cons_output_end(outer);
	CHECK(record_sequence(record) == 102U, "2: after both ends %u", record_sequence(record));

	/* 3: an abandoned ownership leaves the sequence odd; the next owner does not turn it even at once. */
	outer = pcat_cons_output_begin();
	CHECK((record_sequence(record) & 1U) == 1U, "3: after begin %u", record_sequence(record));
	abandon();
	CHECK((record_sequence(record) & 1U) == 1U, "3: after abandon %u", record_sequence(record));
	outer = pcat_cons_output_begin();
	CHECK((record_sequence(record) & 1U) == 1U, "3: after the next begin %u", record_sequence(record));
	pcat_cons_output_end(outer);
	CHECK((record_sequence(record) & 1U) == 0U, "3: after the next end %u", record_sequence(record));

	/* 4: a write that changed the sequence behind the owner's back; the end goes to the next even value. */
	outer = pcat_cons_output_begin();
	pcat_console_output_test_set_sequence(200U);
	pcat_cons_output_end(outer);
	CHECK(record_sequence(record) == 202U, "4: after end %u", record_sequence(record));
}

static void
t14(const char *name)
{
	const struct pcat_early_screen *record;

	record = screen_setup(name, fb_pixels, FB_WIDTH, FB_HEIGHT);
	if (record == NULL)
		return;
	pcat_console_output_test_suspend();
	hal_putc('x');
	CHECK(record->drawn == 0U, "drawn %u", record->drawn);
	CHECK((record_sequence(record) & 1U) == 0U, "sequence %u is odd", record_sequence(record));
}

static void
t15(const char *name)
{
	const struct pcat_early_screen *record;

	record = screen_setup(name, fb_pixels, FB_WIDTH, FB_HEIGHT);
	if (record == NULL)
		return;
	hal_putc('x');
	CHECK(record->drawn == 1U, "before the release: drawn %u", record->drawn);
	pcat_cons_framebuffer_release();
	CHECK(record->drawn == 0U, "drawn %u", record->drawn);
	CHECK((record_sequence(record) & 1U) == 0U, "sequence %u is odd", record_sequence(record));
}

static void
t16(const char *name)
{
	const struct pcat_early_screen *record;
	char line[8];
	unsigned number;
	unsigned column;
	unsigned blank;

	record = screen_setup(name, fb_pixels, FB_WIDTH, FB_HEIGHT);
	if (record == NULL)
		return;

	/* 35 lines "L00".."L34" scroll the 30-row grid by six rows. */
	for (number = 0; number < 35U; number++) {
		line[0] = 'L';
		line[1] = (char)('0' + number / 10U);
		line[2] = (char)('0' + number % 10U);
		line[3] = '\n';
		line[4] = '\0';
		for (column = 0; line[column] != '\0'; column++)
			hal_putc(line[column]);
	}

	CHECK(record_cell(record, 0, 0) == (0x0700U | 'L'), "cell 0,0 is 0x%04x", record_cell(record, 0, 0));
	CHECK(record_cell(record, 0, 1) == (0x0700U | '0'), "cell 0,1 is 0x%04x", record_cell(record, 0, 1));
	CHECK(record_cell(record, 0, 2) == (0x0700U | '6'), "cell 0,2 is 0x%04x", record_cell(record, 0, 2));
	CHECK(record_cell(record, 28, 0) == (0x0700U | 'L'), "cell 28,0 is 0x%04x", record_cell(record, 28, 0));
	CHECK(record_cell(record, 28, 1) == (0x0700U | '3'), "cell 28,1 is 0x%04x", record_cell(record, 28, 1));
	CHECK(record_cell(record, 28, 2) == (0x0700U | '4'), "cell 28,2 is 0x%04x", record_cell(record, 28, 2));
	blank = 0;
	for (column = 0; column < PCAT_EARLY_SCREEN_COLUMNS; column++) {
		if (record_cell(record, 29, column) != 0x0720U)
			blank++;
	}
	CHECK(blank == 0U, "%u cells of the last row are not blank", blank);
	CHECK(record->cursor_row == 29U, "cursor row %u", record->cursor_row);
	CHECK(record->cursor_column == 0U, "cursor column %u", record->cursor_column);
}

static void
t17(const char *name)
{
	const struct pcat_early_screen *record;

	/* Too narrow and too short. */
	record = screen_setup(name, fb_pixels, 320U, 200U);
	if (record == NULL)
		return;
	hal_putc('Z');

	CHECK(record->version == PCAT_EARLY_SCREEN_VERSION, "320x200: version %u", record->version);
	CHECK(record->drawn == 0U, "320x200: drawn %u", record->drawn);
	CHECK(record->physical == 0U, "320x200: physical %llu", (unsigned long long)record->physical);
	CHECK(record->width == 0U, "320x200: width %u", record->width);
	CHECK(record->height == 0U, "320x200: height %u", record->height);
	CHECK(record->stride == 0U, "320x200: stride %u", record->stride);
	CHECK((record_sequence(record) & 1U) == 0U, "320x200: sequence %u is odd", record_sequence(record));

	/* Wide enough but too short: the height alone refuses it. */
	record = screen_setup(name, fb_pixels, 640U, 400U);
	hal_putc('Z');
	CHECK(record->drawn == 0U, "640x400: drawn %u", record->drawn);
	CHECK(record->width == 0U, "640x400: width %u", record->width);
	CHECK(record->height == 0U, "640x400: height %u", record->height);
	CHECK(record->stride == 0U, "640x400: stride %u", record->stride);
}

int
main(int argc, char **argv)
{
	const char *name;

	if (argc < 2) {
		printf("usage: %s T1..T17\n", argv[0]);
		return 2;
	}
	name = argv[1];
	if (strcmp(name, "T1") == 0)
		t1(name);
	else if (strcmp(name, "T2") == 0)
		t2(name);
	else if (strcmp(name, "T3") == 0)
		t3(name);
	else if (strcmp(name, "T4") == 0)
		t4(name);
	else if (strcmp(name, "T5") == 0)
		t5(name);
	else if (strcmp(name, "T6") == 0)
		t6(name);
	else if (strcmp(name, "T7") == 0)
		t7(name);
	else if (strcmp(name, "T8") == 0)
		t8(name);
	else if (strcmp(name, "T9") == 0)
		t9(name);
	else if (strcmp(name, "T10") == 0)
		t10(name);
	else if (strcmp(name, "T11") == 0)
		t11(name);
	else if (strcmp(name, "T12") == 0)
		t12(name);
	else if (strcmp(name, "T13") == 0)
		t13(name);
	else if (strcmp(name, "T14") == 0)
		t14(name);
	else if (strcmp(name, "T15") == 0)
		t15(name);
	else if (strcmp(name, "T16") == 0)
		t16(name);
	else if (strcmp(name, "T17") == 0)
		t17(name);
	else {
		printf("unknown case %s\n", name);
		return 2;
	}
	if (failures != 0)
		return 1;
	printf("PASS %s\n", name);
	fflush(stdout);
	_exit(0);
}

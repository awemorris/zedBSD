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
 *   pcat-cons-ownership-host-test T1 .. T26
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
 *       splash once, paints the screen white, draws the last 22 lines of the
 *       early log, leaves the log as it was, and a second report does nothing
 *   T7  after the kernel published its console nothing is revealed
 *   T8  a log that lost characters is not drawn, the screen is still cleared
 *
 * The HAL's diagnostic lines (T9, T10):
 *
 *   T9  a line of the class hal is kept in the early log and not drawn when
 *       the boot parameters do not name the class
 *   T10 the same line is kept and drawn when they do
 *
 * The grid's place (T11):
 *
 *   T11 on an 800x600 screen the console paints the whole screen white and
 *       draws its 80x34 grid of 8x16 cells in the middle of it
 *
 * The screen the early console hands to the kernel's console (T12..T17):
 *
 *   T12 after "AB\nCD\nEF\n" on a 1920x1080 screen the record describes the
 *       framebuffer and the grid of Gallant cells and holds the cells and
 *       the cursor, with an even sequence
 *   T13 the sequence is odd while the output is owned, at any depth, and
 *       even again after the outermost release (also after an abandon, a
 *       recursion that found it even, and a write that changed it)
 *   T14 a suspended console is not drawn
 *   T15 a released framebuffer is not drawn
 *   T16 a full console moves up eight rows at once: after 35 lines on
 *       640x480 the cells hold L08..L34 and three empty rows, after 40 lines
 *       on 1920x1080 L08..L39 and two empty rows, and the screen is them
 *   T17 a framebuffer too small for the console describes nothing and the
 *       console goes on over VGA text memory, 80x25
 *
 * The screen itself (T18..T22):
 *
 *   T18 after 200 lines of newlines, tabs, backspaces and wrapped lines the
 *       screen is what drawing every cell of the record gives, at both sizes
 *   T19 a fatal report on a suspended console that drew nothing leaves no
 *       pixel of what was on the screen, and its lines follow the log's tail
 *   T20 a fatal report on a loud console whose screen does not show its
 *       cells (stopped in the middle of a scroll) paints every cell again,
 *       whether the console is free, held by the same CPU or held by another
 *   T21 the cursor's picture is left nowhere as it moves, hides and scrolls
 *   T22 after the framebuffer's release nothing is written to it
 *   T23 a fatal report after a stop in the middle of a scroll keeps its first
 *       line, which starts without a newline
 *
 * The loader's text screen record (T24..T26):
 *
 *   T24 a matching record is taken: the loader's pixels stay but for the
 *       progress marks at the top right and the cursor, the cells and the
 *       cursor are the loader's, printing goes on there, and a scroll leaves
 *       the screen as the cells, the picture gone
 *   T25 a record with any one field wrong is not taken: the screen is painted
 *       white and the console starts at the top
 *   T26 no record, a record of zeros (an older loader) and a framebuffer too
 *       small for the console (with a matching record, where nothing is
 *       written to it) start as before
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

#include "bootloader/include/amd64-handoff.h"
#include "drivers/generic/text-draw.h"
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
extern void pcat_console_output_test_start(uint32_t *, unsigned, unsigned, const struct zbl6_text_screen *) __attribute__((weak));
extern void pcat_console_output_test_suspend(void) __attribute__((weak));
extern void pcat_console_output_test_debug_shown(int) __attribute__((weak));
void pcat_cons_early_debug(const char *text, unsigned length);
extern int pcat_console_output_test_suspended(void) __attribute__((weak));
extern uint16_t pcat_console_output_test_cell(unsigned, unsigned) __attribute__((weak));
const char *pcat_cons_early_log(const uint32_t **lost);
void hal_putc(int character);
extern const struct pcat_early_screen *pcat_console_output_test_early_screen(void) __attribute__((weak));
extern void pcat_console_output_test_set_sequence(uint32_t) __attribute__((weak));
extern uint16_t pcat_console_output_test_vga_cell(unsigned, unsigned) __attribute__((weak));
extern void pcat_console_output_test_reentrant_transient(int) __attribute__((weak));
extern void pcat_console_output_test_stop_in_scroll(void) __attribute__((weak));
extern int pcat_console_output_test_state(unsigned *, unsigned *) __attribute__((weak));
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
const struct zbl6_text_screen *bsp_boot_text_screen(void) { return 0; }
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
/* A colour the console never draws, which the screen holds before it. */
#define TEST_FILL	0x00a5c3e1U

/* The screen's white and the colour of the characters and the cursor. */
#define PAPER		0x00ffffffU
#define INK		0x0010141cU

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
	char line[16];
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
	CHECK(count_pixels(PAPER) > 0, "no pixel was painted white");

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
	CHECK(fb_pixels[0] == PAPER, "the first pixel is not white");
	empty_before = count_pixels(PAPER);
	fb_pixels[0] = TEST_FILL;
	pcat_cons_output_fatal();
	CHECK(splash_stops == 1, "second report stopped the splash again (%u)", splash_stops);
	CHECK(fb_pixels[0] == TEST_FILL, "second report painted the screen again");
	CHECK(count_pixels(PAPER) == empty_before - 1, "second report changed the screen");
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
	/* Only the cursor cell (8x16 pixels) is inked on a blank console. */
	CHECK(count_pixels(PAPER) >= FB_PIXELS - 128U, "the screen is not blank (%u white pixels)", count_pixels(PAPER));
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
	unsigned dirt;
	unsigned outside;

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

	/* The grid is 640x544 at 80,28; around it the screen is white. */
	dirt = 0;
	outside = 0;
	for (y = 0; y < SCREEN_HEIGHT; y++) {
		for (x = 0; x < SCREEN_WIDTH; x++) {
			if (screen_pixels[y * SCREEN_WIDTH + x] == TEST_FILL)
				dirt++;
			if (x >= 80U && x < 80U + 640U && y >= 28U && y < 28U + 544U)
				continue;
			if (screen_pixels[y * SCREEN_WIDTH + x] != PAPER)
				outside++;
		}
	}
	CHECK(dirt == 0, "%u pixels of the screen were not painted", dirt);
	CHECK(outside == 0, "%u pixels around the grid are not white", outside);
	CHECK((pcat_console_output_test_cell(0, 0) & 0xffU) == 'A', "the character is not in the first cell");

	/* The cursor, one cell right of the first, is inked there. */
	CHECK(screen_pixels[28U * SCREEN_WIDTH + 80U + 8U] == INK, "the cursor is not at cell 0,1 of the grid (0x%06x)",
	    screen_pixels[28U * SCREEN_WIDTH + 80U + 8U]);
	CHECK(screen_pixels[28U * SCREEN_WIDTH + 80U] == PAPER, "the first cell is not white under the character");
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

static unsigned screen_differs(const uint32_t *screen, unsigned width, unsigned height, const struct pcat_early_screen *record, int with_cursor);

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
	CHECK(record->origin_x == 480U && record->origin_y == 166U, "origin %u,%u", record->origin_x, record->origin_y);
	CHECK(record->rows == 34U, "rows %u", record->rows);
	CHECK(record->cell_width == 12U && record->cell_height == 22U, "cell %ux%u", record->cell_width, record->cell_height);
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
	unsigned differ;

	record = screen_setup(name, fb_pixels, FB_WIDTH, FB_HEIGHT);
	if (record == NULL)
		return;

	/* 35 lines "L00".."L34": the 30-row grid moves eight rows up once. */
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
	CHECK(record_cell(record, 0, 2) == (0x0700U | '8'), "cell 0,2 is 0x%04x", record_cell(record, 0, 2));
	CHECK(record_cell(record, 26, 0) == (0x0700U | 'L'), "cell 26,0 is 0x%04x", record_cell(record, 26, 0));
	CHECK(record_cell(record, 26, 1) == (0x0700U | '3'), "cell 26,1 is 0x%04x", record_cell(record, 26, 1));
	CHECK(record_cell(record, 26, 2) == (0x0700U | '4'), "cell 26,2 is 0x%04x", record_cell(record, 26, 2));
	blank = 0;
	for (column = 0; column < 3U * PCAT_EARLY_SCREEN_COLUMNS; column++) {
		if (record_cell(record, 27U + column / PCAT_EARLY_SCREEN_COLUMNS, column % PCAT_EARLY_SCREEN_COLUMNS) != 0x0720U)
			blank++;
	}
	CHECK(blank == 0U, "%u cells of the last three rows are not blank", blank);
	CHECK(record->cursor_row == 27U, "cursor row %u", record->cursor_row);
	CHECK(record->cursor_column == 0U, "cursor column %u", record->cursor_column);
	differ = screen_differs(fb_pixels, FB_WIDTH, FB_HEIGHT, record, 1);
	CHECK(differ == 0U, "640x480: %u pixels differ", differ);

	/* 40 lines "L00".."L39" on the 34-row grid of a large screen. */
	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	if (record == NULL)
		return;
	put_lines(40U);
	CHECK(record->rows == 34U, "1920x1080: rows %u", record->rows);
	CHECK(record_cell(record, 0, 1) == (0x0700U | '0'), "1920x1080: cell 0,1 is 0x%04x", record_cell(record, 0, 1));
	CHECK(record_cell(record, 0, 2) == (0x0700U | '8'), "1920x1080: cell 0,2 is 0x%04x", record_cell(record, 0, 2));
	CHECK(record_cell(record, 31, 1) == (0x0700U | '3'), "1920x1080: cell 31,1 is 0x%04x", record_cell(record, 31, 1));
	CHECK(record_cell(record, 31, 2) == (0x0700U | '9'), "1920x1080: cell 31,2 is 0x%04x", record_cell(record, 31, 2));
	CHECK(record_cell(record, 32, 0) == 0x0720U, "1920x1080: cell 32,0 is 0x%04x", record_cell(record, 32, 0));
	CHECK(record_cell(record, 33, 0) == 0x0720U, "1920x1080: cell 33,0 is 0x%04x", record_cell(record, 33, 0));
	CHECK(record->cursor_row == 32U, "1920x1080: cursor row %u", record->cursor_row);
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "1920x1080: %u pixels differ", differ);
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

	CHECK(record->rows == 0U && record->cell_width == 0U && record->cell_height == 0U,
	    "320x200: rows %u, cell %ux%u", record->rows, record->cell_width, record->cell_height);

	/* The text memory holds 25 rows: the last of 30 lines is on row 23. */
	if (pcat_console_output_test_vga_cell == NULL) {
		printf("FAIL %s: cons.c has no VGA fixture\n", name);
		failures++;
		return;
	}
	put_lines(30U);
	CHECK(pcat_console_output_test_vga_cell(23, 0) == cell_of('L') &&
	    pcat_console_output_test_vga_cell(23, 1) == cell_of('2') &&
	    pcat_console_output_test_vga_cell(23, 2) == cell_of('9'),
	    "row 23 of the text memory is not L29 (0x%04x 0x%04x 0x%04x)",
	    pcat_console_output_test_vga_cell(23, 0), pcat_console_output_test_vga_cell(23, 1), pcat_console_output_test_vga_cell(23, 2));
	CHECK((pcat_console_output_test_vga_cell(24, 0) & 0xffU) == ' ', "row 24 of the text memory is not blank");

	/* Wide enough but too short: the height alone refuses it. */
	record = screen_setup(name, fb_pixels, 640U, 400U);
	hal_putc('Z');
	CHECK(record->drawn == 0U, "640x400: drawn %u", record->drawn);
	CHECK(record->width == 0U, "640x400: width %u", record->width);
	CHECK(record->height == 0U, "640x400: height %u", record->height);
	CHECK(record->stride == 0U, "640x400: stride %u", record->stride);
}

#define HUGE_WIDTH	2880U
#define HUGE_HEIGHT	1800U

static uint32_t huge_pixels[HUGE_WIDTH * HUGE_HEIGHT];
static uint32_t reference_pixels[HUGE_WIDTH * HUGE_HEIGHT];

/*
 * Reports how many pixels of a screen differ from the record's cells all
 * drawn on a white screen, with the cursor when asked.
 */
static unsigned
screen_differs(
	const uint32_t *screen,
	unsigned width,
	unsigned height,
	const struct pcat_early_screen *record,
	int with_cursor)
{
	struct drv_text_layout layout;
	struct drv_text_surface surface;
	unsigned row;
	unsigned column;
	unsigned index;
	unsigned differ;

	drv_text_layout_make(&layout, width, height);
	surface.pixels = reference_pixels;
	surface.width = width;
	surface.height = height;
	surface.stride = width;
	surface.count = (uint64_t)width * height;
	surface.rgbx = 0;
	drv_text_fill(&surface, 0U, 0U, width, height, PAPER);
	for (row = 0; row < layout.rows; row++)
		drv_text_draw(&surface, &layout, row, 0U, &record->cells[row * 80U], 80U, 0);
	if (with_cursor) {
		(void)pcat_console_output_test_state(&row, &column);
		if (row < layout.rows && column < 80U)
			drv_text_draw(&surface, &layout, row, column, &record->cells[row * 80U + column], 1U, 1);
	}
	differ = 0;
	for (index = 0; index < width * height; index++) {
		if (screen[index] != reference_pixels[index])
			differ++;
	}
	return differ;
}

/* Writes a string through the console. */
static void
put_text(const char *text)
{
	for (; *text != '\0'; text++)
		hal_putc((unsigned char)*text);
}

/* Writes lines of every kind: wrapped ones, tabs, backspaces and returns. */
static void
put_messy(unsigned lines)
{
	char number[16];
	unsigned line;
	unsigned column;

	for (line = 0; line < lines; line++) {
		snprintf(number, sizeof(number), "%u:", line);
		put_text(number);
		switch (line % 5U) {
		case 0:
			for (column = 0; column < 100U; column++)
				hal_putc('a' + (int)((line + column) % 26U));
			break;
		case 1:
			put_text("a\tbb\tccc");
			break;
		case 2:
			put_text("abc\b\bXY");
			break;
		case 3:
			put_text("hello\rHE");
			break;
		default:
			break;
		}
		hal_putc('\n');
	}
}

/* The number of pixels of a colour on a screen. */
static unsigned
pixels_of(const uint32_t *screen, size_t count, uint32_t value)
{
	unsigned n = 0;
	size_t i;

	for (i = 0; i < count; i++)
		if (screen[i] == value)
			n++;
	return n;
}

static void
dirty(uint32_t *screen, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++)
		screen[i] = TEST_FILL;
}

static void
t18(const char *name)
{
	const struct pcat_early_screen *record;
	unsigned differ;

	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	if (record == NULL)
		return;
	put_messy(200U);
	put_text("tail");
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "1920x1080: %u pixels differ", differ);

	record = screen_setup(name, huge_pixels, HUGE_WIDTH, HUGE_HEIGHT);
	if (record == NULL)
		return;
	put_messy(200U);
	put_text("tail");
	differ = screen_differs(huge_pixels, HUGE_WIDTH, HUGE_HEIGHT, record, 1);
	CHECK(differ == 0U, "2880x1800: %u pixels differ", differ);
}

static void
t19(const char *name)
{
	const struct pcat_early_screen *record;
	size_t count;
	unsigned differ;

	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	if (record == NULL)
		return;
	count = (size_t)BIG_WIDTH * BIG_HEIGHT;
	put_lines(40U);
	dirty(big_pixels, count);
	pcat_console_output_test_suspend();

	/* Nothing is drawn while suspended, scrolling included. */
	put_lines(40U);
	CHECK(pixels_of(big_pixels, count, TEST_FILL) == count, "a suspended console drew");

	pcat_cons_output_fatal();
	put_text("report 1\nreport 2\nreport 3\nreport 4\nreport 5\n");
	CHECK(pixels_of(big_pixels, count, TEST_FILL) == 0U, "%u pixels of the old screen are left", pixels_of(big_pixels, count, TEST_FILL));
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "%u pixels differ from the cells", differ);

	/* The tail of the 26 (34 - 8) lines, the report below it. */
	CHECK(record_cell(record, 0, 1) == cell_of('1') && record_cell(record, 0, 2) == cell_of('4'),
	    "row 0 is not L14 (0x%04x 0x%04x)", record_cell(record, 0, 1), record_cell(record, 0, 2));
	CHECK(record_cell(record, 25, 1) == cell_of('3') && record_cell(record, 25, 2) == cell_of('9'),
	    "row 25 is not L39");
	CHECK(record_cell(record, 26, 0) == cell_of('r') && record_cell(record, 26, 7) == cell_of('1'),
	    "row 26 is not the report's first line");
	CHECK(record_cell(record, 30, 7) == cell_of('5'), "row 30 is not the report's last line");
}

/* Makes the screen show other than the cells, as a scroll stopped in the middle leaves it. */
static void
half_scrolled(const struct pcat_early_screen *record)
{
	uint16_t *cells;

	cells = (uint16_t *)(uintptr_t)record->cells;
	memmove(cells, cells + 80U, 10U * 80U * sizeof(cells[0]));
	dirty(big_pixels, (size_t)BIG_WIDTH * BIG_HEIGHT);
}

/* A fatal report, its lines, and a second report on a half scrolled screen. */
static void
t20_report(const char *name, const struct pcat_early_screen *record, const char *condition)
{
	static uint32_t before[BIG_WIDTH * BIG_HEIGHT];
	unsigned differ;

	pcat_cons_output_fatal();
	put_text("fatal 1\nfatal 2\nfatal 3\nfatal 4\nfatal 5\n");
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "%s: %u pixels differ from the cells", condition, differ);

	/* A second report paints nothing: a pixel changed meanwhile stays. */
	big_pixels[0] = TEST_FILL;
	memcpy(before, big_pixels, sizeof(before));
	pcat_cons_output_fatal();
	CHECK(memcmp(before, big_pixels, sizeof(before)) == 0, "%s: a second report changed the screen", condition);
}

static void
t20(const char *name)
{
	const struct pcat_early_screen *record;
	uint64_t token;

	/* The console is free. */
	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	if (record == NULL)
		return;
	put_lines(50U);
	half_scrolled(record);
	t20_report(name, record, "free");

	/* The same CPU holds it. */
	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	put_lines(50U);
	token = pcat_cons_output_begin();
	half_scrolled(record);
	t20_report(name, record, "held by the same CPU");
	pcat_cons_output_end(token);

	/* Another CPU holds it and never lets go: the report goes on without it. */
	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	put_lines(50U);
	half_scrolled(record);
	set_clock(0, WAIT_TSC / 4);
	start_b(2);
	pcat_console_output_test_set_cpu(0);
	t20_report(name, record, "held by another CPU");
	b_go = 1;
}

static void
t21(const char *name)
{
	const struct pcat_early_screen *record;
	unsigned differ;

	if (pcat_console_output_test_reentrant_transient == NULL) {
		printf("FAIL %s: cons.c has no transient fixture\n", name);
		failures++;
		return;
	}
	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	if (record == NULL)
		return;
	put_lines(40U);
	put_text("abc\rx\b\tq");
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "after moves: %u pixels differ", differ);

	/* The cursor is outside the grid for a moment: it is drawn nowhere. */
	pcat_console_output_test_reentrant_transient('y');
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 0);
	CHECK(differ == 0U, "hidden: %u pixels differ", differ);
	hal_putc('z');
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "shown again: %u pixels differ", differ);
	put_text("\n\n\n\n\n");
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "after scrolls: %u pixels differ", differ);
}

static void
t22(const char *name)
{
	const struct pcat_early_screen *record;
	static uint32_t before[BIG_WIDTH * BIG_HEIGHT];

	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	if (record == NULL)
		return;
	put_lines(40U);
	pcat_cons_framebuffer_release();
	memcpy(before, big_pixels, sizeof(before));
	put_messy(50U);
	CHECK(memcmp(before, big_pixels, sizeof(before)) == 0, "the framebuffer was written after its release");
}

/* Reports whether a row of the record starts with a text. */
static int
row_holds(const struct pcat_early_screen *record, const char *text)
{
	unsigned row;
	unsigned column;

	for (row = 0; row < record->rows; row++) {
		for (column = 0; text[column] != '\0'; column++) {
			if (record_cell(record, row, column) != cell_of(text[column]))
				break;
		}
		if (text[column] == '\0')
			return 1;
	}
	return 0;
}

static void
t23(const char *name)
{
	const struct pcat_early_screen *record;
	unsigned differ;

	if (pcat_console_output_test_stop_in_scroll == NULL) {
		printf("FAIL %s: cons.c has no scroll fixture\n", name);
		failures++;
		return;
	}
	record = screen_setup(name, big_pixels, BIG_WIDTH, BIG_HEIGHT);
	if (record == NULL)
		return;
	put_lines(50U);

	/* Stopped inside a scroll: the report's first line has no newline before it. */
	pcat_console_output_test_stop_in_scroll();
	pcat_cons_output_fatal();
	put_text("amd64 fault v=0e\nfatal: f.c:1: m\n");
	CHECK(row_holds(record, "amd64 fault v=0e"), "the report's first line is not on the screen");
	CHECK(row_holds(record, "fatal: f.c:1: m"), "the report's second line is not on the screen");
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "%u pixels differ from the cells", differ);
}

/* The colour of the loader's picture, its mark beside the grid, and its runtime step's dim blocks. */
#define PICTURE		0x00336699U
#define KEEPSAKE	0x00123456U
#define MARK_DIM	0x00404040U

/* The physical base the fixture gives its framebuffer. */
#define FIXTURE_BASE	0ULL

/* The screen the loader would have left, without its progress marks. */
static uint32_t loader_pixels[BIG_WIDTH * BIG_HEIGHT];

/* Gives the record the checksum that makes its bytes add up to zero. */
static void
seal_record(struct zbl6_text_screen *screen)
{
	const uint8_t *bytes;
	uint8_t sum;
	size_t index;

	screen->checksum = 0U;
	bytes = (const uint8_t *)screen;
	sum = 0U;
	for (index = 0; index < sizeof(*screen); index++)
		sum = (uint8_t)(sum + bytes[index]);
	screen->checksum = (uint8_t)(0U - sum);
}

/* Puts a line of text into the record. */
static void
record_text(struct zbl6_text_screen *screen, unsigned row, unsigned column, const char *text)
{
	for (; *text != '\0'; text++)
		screen->text[row][column++] = (uint8_t)*text;
}

/*
 * Makes the record the loader would write for a screen of this size: two
 * lines of text, a few characters under the progress marks' corner, a picture
 * in the middle and the cursor on the fourth row.
 */
static void
make_record(struct zbl6_text_screen *screen, unsigned width, unsigned height)
{
	struct drv_text_layout layout;
	unsigned row;
	unsigned column;

	drv_text_layout_make(&layout, width, height);
	memset(screen, 0, sizeof(*screen));
	screen->magic = ZBL6_TEXT_SCREEN_MAGIC;
	screen->version = ZBL6_TEXT_SCREEN_VERSION;
	screen->size = sizeof(*screen);
	screen->scale = layout.scale;
	screen->columns = layout.columns;
	screen->rows = layout.rows;
	screen->left = layout.left;
	screen->top = layout.top;
	screen->cursor_row = 3U;
	screen->cursor_column = 0U;
	screen->framebuffer_base = FIXTURE_BASE;
	screen->width = width;
	screen->height = height;
	screen->stride = width;
	screen->format = ZBL6_FRAMEBUFFER_BGRX8888;
	memset(screen->text, ' ', sizeof(screen->text));
	record_text(screen, 0U, 0U, "zedBSD loader");
	record_text(screen, 0U, 74U, "XY~");
	record_text(screen, 1U, 0U, "Loading the kernel");
	record_text(screen, 2U, 78U, "Z!");
	for (row = 10U; row < 14U; row++)
		for (column = 30U; column < 50U; column++)
			screen->text[row][column] = 0U;
	seal_record(screen);
}

/* Draws what the loader leaves on the screen; marks adds its progress marks at the top right. */
static void
draw_loader_screen(uint32_t *pixels, unsigned width, unsigned height, const struct zbl6_text_screen *screen, int marks)
{
	struct drv_text_layout layout;
	struct drv_text_surface surface;
	uint16_t cells[80];
	unsigned row;
	unsigned column;

	drv_text_layout_make(&layout, width, height);
	surface.pixels = pixels;
	surface.width = width;
	surface.height = height;
	surface.stride = width;
	surface.count = (uint64_t)width * height;
	surface.rgbx = 0;
	drv_text_fill(&surface, 0U, 0U, width, height, PAPER);
	for (row = 0; row < layout.rows; row++) {
		for (column = 0; column < 80U; column++)
			cells[column] = (uint16_t)(0x0700U | screen->text[row][column]);
		drv_text_draw(&surface, &layout, row, 0U, cells, 80U, 0);
		for (column = 0; column < 80U; column++) {
			if (screen->text[row][column] == 0U)
				drv_text_fill(&surface, layout.left + column * layout.cell_width, layout.top + row * layout.cell_height,
				    layout.cell_width, layout.cell_height, PICTURE);
		}
	}
	drv_text_fill(&surface, 0U, height - 1U, 1U, 1U, KEEPSAKE);
	if (marks) {
		drv_text_fill(&surface, width - 136U, 0U, 136U, 40U, 0x000000U);
		drv_text_fill(&surface, width - 128U, 8U, 24U, 16U, PAPER);
		drv_text_fill(&surface, width - 128U, 50U, 8U, 6U, MARK_DIM);
	}
}

/* Reports how many pixels differ from the loader's screen of the record with the cursor on it. */
static unsigned
loader_differs(const uint32_t *screen, unsigned width, unsigned height, const struct zbl6_text_screen *expected)
{
	struct drv_text_layout layout;
	struct drv_text_surface surface;
	uint16_t cell;
	unsigned index;
	unsigned differ;

	draw_loader_screen(loader_pixels, width, height, expected, 0);
	drv_text_layout_make(&layout, width, height);
	surface.pixels = loader_pixels;
	surface.width = width;
	surface.height = height;
	surface.stride = width;
	surface.count = (uint64_t)width * height;
	surface.rgbx = 0;
	cell = (uint16_t)(0x0700U | expected->text[expected->cursor_row][expected->cursor_column]);
	drv_text_draw(&surface, &layout, expected->cursor_row, expected->cursor_column, &cell, 1U, 1);
	differ = 0;
	for (index = 0; index < width * height; index++) {
		if (screen[index] != loader_pixels[index])
			differ++;
	}
	return differ;
}

/* Reports whether every cell of the record holds the loader's character, or a blank past the grid. */
static unsigned
cells_differ(const struct pcat_early_screen *record, const struct zbl6_text_screen *screen)
{
	unsigned row;
	unsigned column;
	unsigned differ;
	uint16_t expected;

	differ = 0;
	for (row = 0; row < PCAT_EARLY_SCREEN_ROWS; row++) {
		for (column = 0; column < PCAT_EARLY_SCREEN_COLUMNS; column++) {
			expected = 0x0720U;
			if (row < screen->rows)
				expected = (uint16_t)(0x0700U | screen->text[row][column]);
			if (record_cell(record, row, column) != expected)
				differ++;
		}
	}
	return differ;
}

/* Takes a matching record on a screen of the given size and prints on. */
static void
record_taken(const char *name, unsigned width, unsigned height)
{
	static struct zbl6_text_screen screen;
	const struct pcat_early_screen *record;
	unsigned differ;
	unsigned index;
	unsigned picture;

	make_record(&screen, width, height);
	draw_loader_screen(big_pixels, width, height, &screen, 1);
	pcat_console_output_test_start(big_pixels, width, height, &screen);
	record = pcat_console_output_test_early_screen();

	/* Nothing is painted but the marks' corner and the cursor. */
	differ = loader_differs(big_pixels, width, height, &screen);
	CHECK(differ == 0U, "%ux%u: %u pixels differ from the loader's screen", width, height, differ);
	differ = cells_differ(record, &screen);
	CHECK(differ == 0U, "%ux%u: %u cells differ from the record", width, height, differ);
	CHECK(record->cursor_row == 3U && record->cursor_column == 0U, "%ux%u: cursor %u,%u", width, height,
	    record->cursor_row, record->cursor_column);
	CHECK(record->drawn == 1U, "%ux%u: drawn %u", width, height, record->drawn);
	CHECK((record_sequence(record) & 1U) == 0U, "%ux%u: sequence %u is odd", width, height, record_sequence(record));

	/* The console's own output goes on from the loader's cursor, the picture kept. */
	put_text("after\n");
	record_text(&screen, 3U, 0U, "after");
	screen.cursor_row = 4U;
	differ = loader_differs(big_pixels, width, height, &screen);
	CHECK(differ == 0U, "%ux%u: %u pixels differ after a line", width, height, differ);
	differ = cells_differ(record, &screen);
	CHECK(differ == 0U, "%ux%u: %u cells differ after a line", width, height, differ);

	/* A scroll moves the loader's lines up and leaves no part of the picture. */
	put_lines(40U);
	big_pixels[(uint64_t)(height - 1U) * width] = PAPER;
	differ = screen_differs(big_pixels, width, height, record, 1);
	CHECK(differ == 0U, "%ux%u: %u pixels differ after a scroll", width, height, differ);
	picture = 0;
	for (index = 0; index < width * height; index++) {
		if (big_pixels[index] == PICTURE)
			picture++;
	}
	CHECK(picture == 0U, "%ux%u: %u pixels of the picture are left", width, height, picture);
}

static void
t24(const char *name)
{
	if (pcat_console_output_test_start == NULL ||
	    pcat_console_output_test_early_screen == NULL) {
		printf("FAIL %s: cons.c has no record fixture\n", name);
		failures++;
		return;
	}
	pcat_console_output_test_set_cpu(0);

	/* A large screen, and one where the marks reach the grid's first rows. */
	record_taken(name, BIG_WIDTH, BIG_HEIGHT);
	record_taken(name, 1024U, 768U);
}

/* Starts over a screen of the given record that must not be taken, and checks it starts from the top. */
static void
check_started_from_top(const char *name, const char *what, const struct zbl6_text_screen *screen)
{
	const struct pcat_early_screen *record;
	unsigned index;
	unsigned differ;
	unsigned left;
	unsigned cells;

	for (index = 0; index < BIG_WIDTH * BIG_HEIGHT; index++)
		big_pixels[index] = TEST_FILL;
	pcat_console_output_test_start(big_pixels, BIG_WIDTH, BIG_HEIGHT, screen);
	record = pcat_console_output_test_early_screen();

	left = 0;
	for (index = 0; index < BIG_WIDTH * BIG_HEIGHT; index++) {
		if (big_pixels[index] == TEST_FILL)
			left++;
	}
	CHECK(left == 0U, "%s: %u pixels were not painted", what, left);
	cells = 0;
	for (index = 0; index < PCAT_EARLY_SCREEN_CELLS; index++) {
		if (record->cells[index] != 0x0720U)
			cells++;
	}
	CHECK(cells == 0U, "%s: %u cells are not blank", what, cells);
	CHECK(record->cursor_row == 0U && record->cursor_column == 0U, "%s: cursor %u,%u", what,
	    record->cursor_row, record->cursor_column);
	differ = screen_differs(big_pixels, BIG_WIDTH, BIG_HEIGHT, record, 1);
	CHECK(differ == 0U, "%s: %u pixels differ from a blank screen", what, differ);
}

static void
t25(const char *name)
{
	static const char *const cases[] = {
		"magic", "version", "size", "checksum", "scale", "columns", "rows", "left", "top",
		"cursor row", "huge cursor row", "cursor column", "huge cursor column", "framebuffer base",
		"width", "height", "stride", "format", "control character", "delete character",
		"high character", "last unused character"
	};
	static struct zbl6_text_screen screen;
	unsigned index;

	if (pcat_console_output_test_start == NULL ||
	    pcat_console_output_test_early_screen == NULL) {
		printf("FAIL %s: cons.c has no record fixture\n", name);
		failures++;
		return;
	}
	pcat_console_output_test_set_cpu(0);

	/* The record the cases start from is taken, so each refusal is the case's own. */
	make_record(&screen, BIG_WIDTH, BIG_HEIGHT);
	draw_loader_screen(big_pixels, BIG_WIDTH, BIG_HEIGHT, &screen, 0);
	pcat_console_output_test_start(big_pixels, BIG_WIDTH, BIG_HEIGHT, &screen);
	CHECK((pcat_console_output_test_cell(0, 0) & 0xffU) == 'z', "the unchanged record was not taken");

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		make_record(&screen, BIG_WIDTH, BIG_HEIGHT);
		switch (index) {
		case 0:
			screen.magic ^= 1U;
			break;
		case 1:
			screen.version++;
			break;
		case 2:
			screen.size--;
			break;
		case 3:
			break;
		case 4:
			screen.scale = 2U;
			break;
		case 5:
			screen.columns = 79U;
			break;
		case 6:
			screen.rows = 33U;
			break;
		case 7:
			screen.left++;
			break;
		case 8:
			screen.top++;
			break;
		case 9:
			screen.cursor_row = screen.rows;
			break;
		case 10:
			screen.cursor_row = 0xffffffffU;
			break;
		case 11:
			screen.cursor_column = 80U;
			break;
		case 12:
			screen.cursor_column = 0xffffffffU;
			break;
		case 13:
			screen.framebuffer_base += 0x1000U;
			break;
		case 14:
			screen.width--;
			break;
		case 15:
			screen.height--;
			break;
		case 16:
			screen.stride++;
			break;
		case 17:
			screen.format = ZBL6_FRAMEBUFFER_RGBX8888;
			break;
		case 18:
			screen.text[0][0] = 0x1fU;
			break;
		case 19:
			screen.text[1][2] = 0x7fU;
			break;
		case 20:
			screen.text[0][79] = 0x80U;
			break;
		default:
			screen.text[33][79] = 0xffU;
			break;
		}
		seal_record(&screen);
		if (index == 3)
			screen.checksum++;
		check_started_from_top(name, cases[index], &screen);
	}
}

/* A framebuffer smaller than the marks' corner, in the middle of pixels that must stay. */
static uint32_t small_pixels[120U * 48U + 2U * 4096U];

static void
t26(const char *name)
{
	static struct zbl6_text_screen screen;
	unsigned index;
	unsigned written;

	if (pcat_console_output_test_start == NULL ||
	    pcat_console_output_test_early_screen == NULL ||
	    pcat_console_output_test_vga_cell == NULL) {
		printf("FAIL %s: cons.c has no record fixture\n", name);
		failures++;
		return;
	}
	pcat_console_output_test_set_cpu(0);
	check_started_from_top(name, "no record", NULL);
	memset(&screen, 0, sizeof(screen));
	check_started_from_top(name, "a record of zeros", &screen);

	/* A screen the console does not draw on keeps every pixel, record or not. */
	make_record(&screen, BIG_WIDTH, BIG_HEIGHT);
	for (index = 0; index < sizeof(small_pixels) / sizeof(small_pixels[0]); index++)
		small_pixels[index] = TEST_FILL;
	pcat_console_output_test_start(small_pixels + 4096U, 120U, 48U, &screen);
	hal_putc('Q');
	written = 0;
	for (index = 0; index < sizeof(small_pixels) / sizeof(small_pixels[0]); index++) {
		if (small_pixels[index] != TEST_FILL)
			written++;
	}
	CHECK(written == 0U, "%u pixels of a small screen were written", written);
	CHECK(pcat_console_output_test_vga_cell(0, 0) == cell_of('Q'), "the character is not in the text memory");
}

int
main(int argc, char **argv)
{
	const char *name;

	if (argc < 2) {
		printf("usage: %s T1..T26\n", argv[0]);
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
	else if (strcmp(name, "T18") == 0)
		t18(name);
	else if (strcmp(name, "T19") == 0)
		t19(name);
	else if (strcmp(name, "T20") == 0)
		t20(name);
	else if (strcmp(name, "T21") == 0)
		t21(name);
	else if (strcmp(name, "T22") == 0)
		t22(name);
	else if (strcmp(name, "T23") == 0)
		t23(name);
	else if (strcmp(name, "T24") == 0)
		t24(name);
	else if (strcmp(name, "T25") == 0)
		t25(name);
	else if (strcmp(name, "T26") == 0)
		t26(name);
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

/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PC/AT early console.
 *
 * This is output only, and only until the kernel publishes kernel_putc.
 * It exists so the HAL and the earliest kernel initialization can report
 * diagnostics through hal_printf() before /dev/graphics and /dev/console
 * are up. The keyboard belongs to drivers/isa/ps2-8042.c and
 * the text grid to drivers/platform/pcat/graphics/text.c.
 *
 * The screen looks as the loader's text screen does: the characters of
 * drivers/generic/text-draw.c in the middle of a white framebuffer, or 25
 * rows of the VGA text memory when there is no framebuffer to draw on.  When
 * the loader left a record of its own text screen that matches the
 * framebuffer and the grid, the console goes on from it without painting the
 * screen.
 */

#include <hal/hal.h>

#include <kern/kcrt.h>

#include "../asm.h"
#include "../bsp.h"
#include "../defs.h"
#include "../irq.h"
#include "bootloader/include/amd64-handoff.h"
#include "drivers/generic/text-draw.h"
#include "drivers/platform/pcat/graphics/early-screen.h"
#include "drivers/platform/pcat/graphics/splash.h"
#include "early-log.h"
#include "handoff-validation.h"

#define VGA_MEMORY vga_memory
#define VGA_INDEX	0x3d4U
#define VGA_DATA	0x3d5U

struct console_output_token {
	uint32_t cpu;
	int interrupts_enabled;
	int unowned;
};

/* Bits of the token pcat_cons_output_begin() reports. */
#define CONSOLE_TOKEN_INTERRUPTS	1U
#define CONSOLE_TOKEN_UNOWNED		2U

/*
 * How long a fatal report waits for another CPU's output ownership, in TSC
 * ticks (about one to four seconds at 1 to 4 GHz), and the number of
 * spins that bounds it where the TSC does not advance.
 */
#define CONSOLE_FATAL_WAIT_TSC		(1ULL << 32)
#define CONSOLE_FATAL_WAIT_SPINS	(1U << 28)

static volatile uint16_t *vga_memory = (volatile uint16_t *)((uintptr_t)AMD64_IMAGE_BASE + 0xb8000U);
static unsigned cursor_row;
static unsigned cursor_column;
static uint8_t current_attribute = 0x07U;
static int cursor_visible = 1;
static int console_suspended;

/* Whether the boot parameters ask for the HAL's diagnostic lines on the screen (kmsg.debug=hal). */
static int early_debug_shown;

static const struct zbl6_framebuffer *framebuffer;
static volatile uint32_t *framebuffer_pixels;
/*
 * The columns of the console, and the rows of the VGA text memory.  On a
 * framebuffer the grid is the loader's (drv_text_layout_make()), which has
 * the same columns.
 */
#define PCAT_CONS_COLUMNS	PCAT_EARLY_SCREEN_COLUMNS
#define PCAT_CONS_VGA_ROWS	25U
/*
 * The rows a full framebuffer console moves up at once: the framebuffer is
 * uncached until the kernel maps it, so moving a row at a time would redraw
 * most of the screen for every line.
 */
#define PCAT_CONS_SCROLL_ROWS	8U

/* The smallest framebuffer the console draws on. */
#define PCAT_CONS_LEAST_WIDTH	640U
#define PCAT_CONS_LEAST_HEIGHT	480U

_Static_assert(DRV_TEXT_COLUMNS == PCAT_EARLY_SCREEN_COLUMNS &&
    DRV_TEXT_ROWS <= PCAT_EARLY_SCREEN_ROWS,
    "the record holds every cell of the grid");
_Static_assert(DRV_TEXT_COLUMNS == ZBL6_TEXT_SCREEN_COLUMNS &&
    DRV_TEXT_ROWS == ZBL6_TEXT_SCREEN_ROWS,
    "the loader's record holds the grid");

/*
 * What the early console drew: the cells (the shadow of the screen), the
 * cursor and the framebuffer it drew on.  The kernel's text console reads it
 * once, through the handoff "pcat.early-screen", to go on from the same
 * screen.  The cells, the cursor and drawn change only under the console's
 * output ownership and only with sequence odd (early_screen_enter_locked()
 * and early_screen_leave_locked()); the identity fields are written once,
 * when the console is initialized.  It is zero until then.
 */
static struct pcat_early_screen early_screen;

/* The grid on the framebuffer, the memory drawn into, and the rows in use. */
static struct drv_text_layout console_layout;
static struct drv_text_surface console_surface;
static unsigned console_rows = PCAT_CONS_VGA_ROWS;

/* Whether a fatal report has had the whole screen painted; set once. */
static int console_fatal_painted;

static unsigned drawn_cursor_row;
static unsigned drawn_cursor_column;
static int framebuffer_cursor_drawn;

/*
 * What the early console printed, kept for the kernel's log.  It is written
 * under the console's output ownership, and only while the kernel has not
 * published its console; the kernel reads it after that.
 */
static struct pcat_early_log early_log;

/*
 * Console output is a leaf HAL service: it is used before the scheduler and
 * lock-rank machinery exist, from IRQ-disabled paths, and while reporting a
 * fault.  Keep its serialization self-contained.  The high word identifies
 * the physical CPU and the low word is a recursion depth.  Updating both in
 * one atomic operation closes the NMI window between publishing ownership and
 * publishing recursion state.
 *
 * Recursion is not used by the ordinary output implementation; every public
 * entry point calls a non-recursive locked helper.  It remains supported so a
 * fault or NMI on the CPU already printing can report the failure rather than
 * deadlocking on itself.  IRQ disabling prevents migration during ownership.
 */
static uint64_t console_output_state;

/*
 * A stopped or stopping CPU can never release the ownership it holds, and a
 * CPU that still runs may never release it either.  Two sticky
 * marks let a fatal report go on regardless.  console_output_fatal is set
 * when a fatal report starts (pcat_cons_output_fatal); from then on a wait
 * for another CPU's ownership is bounded.  console_output_lockless is set
 * when that bound ran out once: later outputs of this stop no longer wait
 * and write without the ownership.  Neither mark is ever cleared.
 */
static uint32_t console_output_fatal;
static uint32_t console_output_lockless;

#ifdef KERN_CONSOLE_OUTPUT_TEST
static __thread uint32_t console_test_cpu;
static __thread int console_test_interrupts_enabled = 1;
static uint64_t console_test_clock_now;
static uint64_t console_test_clock_step;
static uint32_t console_test_clock_reads;
#endif

#ifdef KERN_CONSOLE_OUTPUT_TEST
static struct zbl6_framebuffer console_test_framebuffer;

/* The simulated VGA text memory, so that the host test does not touch the real one. */
static volatile uint16_t console_test_vga[DRV_TEXT_ROWS * PCAT_CONS_COLUMNS];
#endif

static int console_interrupt_disable(void);
static void console_interrupt_enable(void);
#ifndef KERN_CONSOLE_OUTPUT_TEST
static void console_cpuid(uint32_t leaf, uint32_t subleaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx);
#endif
static uint32_t console_cpu_identity(void);
static uint64_t console_fatal_clock(void);
static struct console_output_token console_output_lock(void);
static void console_output_unlock(struct console_output_token token);
static void cell_draw_locked(unsigned row, unsigned column, int cursor);
static void write_cell_locked(unsigned row, unsigned column, int character, uint8_t attribute);
static void update_cursor_locked(void);
static void clear_row_locked(unsigned row);
static void reset_locked(void);
static int adopt_screen_locked(const struct zbl6_text_screen *record);
static void erase_marks_locked(void);
static void place_console_locked(void);
static unsigned scroll_locked(void);
static void newline_locked(void);
static void put_graphic_locked(int character);
static void putc_locked(int character);
static void write_n_locked(const char *string, unsigned length);
static int boot_token(const char *word, unsigned word_length, int valued);
static int debug_hal_boot(void);
static int text_has(const char *text, const char *word, unsigned length);
static void quiet_panel_locked(void);
static void reveal_fatal_locked(void);
static void repaint_locked(void);
static int framebuffer_usable(const struct zbl6_framebuffer *candidate);
static void early_screen_describe_locked(void);
static void early_screen_enter_locked(void);
static void early_screen_leave_locked(void);

/*
 * Acquires recursive console-output ownership.
 */
uint64_t
pcat_cons_output_begin(
	void)
{
	struct console_output_token token;
	uint64_t encoded;

	/* Acquires output ownership and preserves the caller's interrupt state. */
	token = console_output_lock();
	encoded = ((uint64_t)token.cpu << 32) |
	    (token.interrupts_enabled != 0 ? CONSOLE_TOKEN_INTERRUPTS : 0U) |
	    (token.unowned != 0 ? CONSOLE_TOKEN_UNOWNED : 0U);

	/* Reports the token required to release this ownership level. */
	return encoded;
}

/*
 * Releases recursive console-output ownership.
 */
void
pcat_cons_output_end(
	uint64_t encoded)
{
	struct console_output_token token;

	/* Reconstructs and releases the saved ownership token. */
	token.cpu = (uint32_t)(encoded >> 32);
	token.interrupts_enabled = (encoded & CONSOLE_TOKEN_INTERRUPTS) != 0;
	token.unowned = (encoded & CONSOLE_TOKEN_UNOWNED) != 0;
	console_output_unlock(token);
}

/*
 * Gives up the output ownership the calling CPU holds, at any depth, before
 * the CPU stops for good; does nothing when another CPU, or nobody, holds
 * it.  Only a CPU's own identity is read, so it is safe in an NMI.
 */
void
pcat_cons_output_abandon(
	void)
{
	uint64_t observed;
	uint32_t cpu;

	/* Identifies the caller and reads the ownership. */
	cpu = console_cpu_identity();
	observed = __atomic_load_n(&console_output_state, __ATOMIC_ACQUIRE);

	/* Clears the ownership only while the caller still holds it. */
	while ((uint32_t)observed != 0 && (uint32_t)(observed >> 32) == cpu) {
		if (__atomic_compare_exchange_n(
		    &console_output_state,
		    &observed,
		    0,
		    0,
		    __ATOMIC_RELEASE,
		    __ATOMIC_ACQUIRE))
			break;
	}
}

/*
 * Reports this CPU's APIC identity from CPUID, without per-CPU state; safe
 * in an NMI and on a fatal stop.
 */
uint32_t
pcat_cpu_identity(
	void)
{
	/* Reports the identity the console names its owner by. */
	return console_cpu_identity();
}

/*
 * Tells the console that a fatal report is starting, so that its waits for
 * another CPU's ownership are bounded from now on, and makes its screen
 * ready for the report: a quiet console is shown, and the screen of one that
 * drew is painted again from its cells, once.
 */
void
pcat_cons_output_fatal(
	void)
{
	struct console_output_token token;

	/* Publishes the sticky mark. */
	__atomic_store_n(&console_output_fatal, 1U, __ATOMIC_RELEASE);

	/* Leaves a console the kernel published alone. */
	if (__atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE) != NULL)
		return;

	/* The ownership, or the bounded wait's leave to go on without it. */
	token = console_output_lock();

	/* Shows the quiet early console so that the report is visible. */
	reveal_fatal_locked();

	/*
	 * A CPU that stopped in the middle of a scroll leaves the cursor below
	 * the last row, where every character up to the next newline is
	 * dropped: the report's first line is not lost that way.
	 */
	if (!console_suspended && cursor_row >= console_rows)
		newline_locked();

	/*
	 * A CPU that stopped in the middle of a scroll or a draw leaves the
	 * screen other than the cells, and a scroll draws only what changes.
	 * The mark is set before the painting so that a fault inside it does
	 * not start it again.
	 */
	if (!console_fatal_painted &&
	    !console_suspended &&
	    framebuffer != NULL &&
	    framebuffer_pixels != NULL) {
		console_fatal_painted = 1;
		repaint_locked();
	}
	console_output_unlock(token);
}

/*
 * Writes one character to the early console, or to the kernel console
 * once the kernel has published one.
 */
void
hal_putc(
	int character)
{
	struct console_output_token token;
	void (*kernel_output)(int c);

	/* Delegates to the kernel console after the handover. */
	kernel_output = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	if (kernel_output != NULL) {
		kernel_output(character);
		return;
	}

	/* Serializes character rendering with all console output. */
	token = console_output_lock();
	pcat_early_log_put(&early_log, character);
	putc_locked(character);
	console_output_unlock(token);
}

/*
 * Keeps one line of the HAL's diagnostics in the copy of the early console,
 * and draws it only when the boot parameters ask for the class hal (or the
 * quiet boot's suspended console takes it as it takes every line).
 */
void
pcat_cons_early_debug(
	const char *text,
	unsigned length)
{
	struct console_output_token token;
	unsigned index;
	int character;

	/* Ignores a missing line. */
	if (text == NULL)
		return;

	/* Serializes the line with all console output. */
	token = console_output_lock();
	for (index = 0; index < length; index++) {
		character = (unsigned char)text[index];
		pcat_early_log_put(&early_log, character);

		/* A shown line takes the whole console path; a hidden line stays in the copy. */
		if (early_debug_shown || console_suspended)
			putc_locked(character);
	}
	console_output_unlock(token);
}

/*
 * Reports the copy of what the early console printed: the text, ending in
 * a NUL, and the number of characters that did not fit.
 */
const char *
pcat_cons_early_log(
	const uint32_t **lost)
{
	/* Names the count of the characters that did not fit. */
	if (lost != NULL)
		*lost = &early_log.lost;

	/* The text kept so far. */
	return early_log.text;
}

/*
 * Writes a bounded byte string at the cursor.
 */
void
pcat_cons_write_n(
	const char *string,
	unsigned length)
{
	struct console_output_token token;

	/* Ignores a missing input string. */
	if (string == NULL)
		return;

	/* Serializes bounded text rendering with all console output. */
	token = console_output_lock();
	write_n_locked(string, length);
	console_output_unlock(token);
}

/*
 * Writes a terminated byte string at the cursor.
 */
void
pcat_cons_write_string(
	const char *string)
{
	unsigned length;

	/* Ignores a missing input string. */
	if (string == NULL)
		return;

	/* Measures the terminated input string. */
	length = 0;
	while (string[length] != '\0')
		length++;

	/* Writes the measured byte range. */
	pcat_cons_write_n(string, length);
}

#ifdef KERN_CONSOLE_OUTPUT_TEST
/*
 * Selects the simulated CPU identity for the output fixture.
 */
void
pcat_console_output_test_set_cpu(
	uint32_t cpu)
{
	/* Publishes the simulated CPU selected by the fixture. */
	console_test_cpu = cpu;
}

/*
 * Sets the simulated TSC the fatal wait reads: it starts at start and
 * advances by step on every read.  Resets the read count.
 */
void
pcat_console_output_test_clock(
	uint64_t start,
	uint64_t step)
{
	/* Publishes the simulated clock and clears the read count. */
	__atomic_store_n(&console_test_clock_step, step, __ATOMIC_RELAXED);
	__atomic_store_n(&console_test_clock_now, start, __ATOMIC_RELAXED);
	__atomic_store_n(&console_test_clock_reads, 0, __ATOMIC_RELAXED);
}

/*
 * Reports how many times the fatal wait read the simulated clock.
 */
uint32_t
pcat_console_output_test_clock_reads(
	void)
{
	/* Reports the count. */
	return __atomic_load_n(&console_test_clock_reads, __ATOMIC_RELAXED);
}

/*
 * Reports the raw ownership state and the two sticky marks.
 */
uint64_t
pcat_console_output_test_raw_state(
	uint32_t *fatal,
	uint32_t *lockless)
{
	/* Publishes the marks when requested. */
	if (fatal != NULL)
		*fatal = __atomic_load_n(&console_output_fatal, __ATOMIC_ACQUIRE);
	if (lockless != NULL)
		*lockless = __atomic_load_n(&console_output_lockless, __ATOMIC_ACQUIRE);

	/* Reports the ownership word. */
	return __atomic_load_n(&console_output_state, __ATOMIC_ACQUIRE);
}

/*
 * Installs a simulated framebuffer of the given size and starts the console
 * over it, placed and started the way prekern_pcat_cons_init() does with a
 * loud boot and the loader's record, or NULL.
 */
static void
console_test_install(
	uint32_t *pixels,
	unsigned width,
	unsigned height,
	const struct zbl6_text_screen *record)
{
	struct console_output_token token;
	int adopted;

	/* Resets the simulated ownership and interrupt state. */
	__atomic_store_n(&console_output_state, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&console_output_fatal, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&console_output_lockless, 0, __ATOMIC_RELAXED);
	console_test_interrupts_enabled = 1;

	/* Installs and initializes the simulated framebuffer. */
	token = console_output_lock();
	memset(
		&console_test_framebuffer,
		0,
		sizeof(console_test_framebuffer));
	console_test_framebuffer.size = (uint64_t)width * height * sizeof(*pixels);
	console_test_framebuffer.width = width;
	console_test_framebuffer.height = height;
	console_test_framebuffer.stride = width;
	console_test_framebuffer.format = ZBL6_FRAMEBUFFER_BGRX8888;
	framebuffer = &console_test_framebuffer;
	framebuffer_pixels = NULL;
	if (framebuffer_usable(&console_test_framebuffer))
		framebuffer_pixels = pixels;
	vga_memory = console_test_vga;
	early_screen.version = PCAT_EARLY_SCREEN_VERSION;
	place_console_locked();
	if (framebuffer_pixels != NULL)
		early_screen_describe_locked();
	framebuffer_cursor_drawn = 0;
	console_fatal_painted = 0;
	console_suspended = 0;
	adopted = adopt_screen_locked(record);
	if (!adopted)
		reset_locked();
	console_output_unlock(token);
}

/*
 * Resets the framebuffer console output fixture.
 */
void
pcat_console_output_test_reset(
	uint32_t *pixels,
	size_t pixel_count)
{
	/* The smallest framebuffer the console draws on. */
	(void)pixel_count;
	console_test_install(
	    pixels,
	    PCAT_CONS_LEAST_WIDTH,
	    PCAT_CONS_LEAST_HEIGHT,
	    NULL);
}

/*
 * Resets the fixture over a simulated framebuffer larger than the text area.
 */
void
pcat_console_output_test_reset_screen(
	uint32_t *pixels,
	unsigned width,
	unsigned height)
{
	/* The text area is placed on the larger screen. */
	console_test_install(pixels, width, height, NULL);
}

/*
 * Starts the fixture over a simulated framebuffer that holds the loader's
 * screen, with the loader's text screen record or NULL.  The framebuffer's
 * physical base is 0.
 */
void
pcat_console_output_test_start(
	uint32_t *pixels,
	unsigned width,
	unsigned height,
	const struct zbl6_text_screen *record)
{
	/* Starts the console the way a loud boot does. */
	console_test_install(pixels, width, height, record);
}

/*
 * Injects reentrant output during a transient newline state.
 */
void
pcat_console_output_test_reentrant_transient(
	int character)
{
	struct console_output_token token;

	/* Models a fault or NMI after newline publishes its transient row. */
	token = console_output_lock();
	cursor_row = console_rows;
	hal_putc(character);
	cursor_row = console_rows - 1U;
	cursor_column = 0;
	console_output_unlock(token);
}

/*
 * Leaves the cursor below the last row, as a CPU that stops in the middle of
 * a scroll does.
 */
void
pcat_console_output_test_stop_in_scroll(
	void)
{
	struct console_output_token token;

	/* The transient state of a newline at the bottom. */
	token = console_output_lock();
	cursor_row = console_rows;
	console_output_unlock(token);
}

/*
 * Suspends the simulated framebuffer console the way a quiet boot does.
 */
void
pcat_console_output_test_suspend(
	void)
{
	struct console_output_token token;

	/* Publishes the suspension under output serialization. */
	token = console_output_lock();
	console_suspended = 1;
	console_output_unlock(token);
}

/*
 * Reports whether the simulated framebuffer console is suspended.
 */
int
pcat_console_output_test_suspended(
	void)
{
	/* Reports the suspension. */
	return __atomic_load_n(&console_suspended, __ATOMIC_ACQUIRE);
}

/*
 * Reports the character and attribute cell of the simulated console.
 */
uint16_t
pcat_console_output_test_cell(
	unsigned row,
	unsigned column)
{
	/* Reports the shadow cell, or 0 outside the geometry. */
	if (row >= console_rows || column >= PCAT_CONS_COLUMNS)
		return 0;
	return early_screen.cells[row * PCAT_CONS_COLUMNS + column];
}

/*
 * Reports the cell of the simulated VGA text memory.
 */
uint16_t
pcat_console_output_test_vga_cell(
	unsigned row,
	unsigned column)
{
	/* Reports the cell, or 0 outside the simulated memory. */
	if (row >= DRV_TEXT_ROWS || column >= PCAT_CONS_COLUMNS)
		return 0;
	return console_test_vga[row * PCAT_CONS_COLUMNS + column];
}

/*
 * Sets whether the boot parameters ask for the HAL's diagnostic lines on
 * the screen, as prekern_pcat_cons_init() reads it from the loader's line.
 */
void
pcat_console_output_test_debug_shown(
	int shown)
{
	/* Takes the answer the boot parameters would give. */
	early_debug_shown = shown;
}

/*
 * Reports the simulated framebuffer cursor state.
 */
int
pcat_console_output_test_state(
	unsigned *row,
	unsigned *column)
{
	struct console_output_token token;
	int valid;

	/* Captures the fixture state under output serialization. */
	token = console_output_lock();
	valid = cursor_row < console_rows;

	/* Checks the column only after the cursor row proves valid. */
	if (valid)
		valid = cursor_column < PCAT_CONS_COLUMNS;

	/* Checks the framebuffer only after the cursor proves valid. */
	if (valid)
		valid = framebuffer != NULL;

	/* Checks mapped pixels only after a framebuffer proves present. */
	if (valid)
		valid = framebuffer_pixels != NULL;

	/* Publishes the current cursor when requested. */
	if (row != NULL)
		*row = cursor_row;

	/* Publishes the current column when requested. */
	if (column != NULL)
		*column = cursor_column;

	/* Releases output serialization after capturing the fixture state. */
	console_output_unlock(token);

	/* Reports whether the captured fixture state is valid. */
	return valid;
}

/*
 * Reports the record the early console keeps of its screen.
 */
const struct pcat_early_screen *
pcat_console_output_test_early_screen(
	void)
{
	/* The record is the console's own; the test only reads it. */
	return &early_screen;
}

/*
 * Puts the record's sequence at the given value without the ownership's
 * rules, to drive its odd and even cases.
 */
void
pcat_console_output_test_set_sequence(
	uint32_t value)
{
	/* Stores the value as the console's own writes do. */
	__atomic_store_n(&early_screen.sequence, value, __ATOMIC_RELAXED);
}
#endif

#ifdef KERN_INPUT_OWNERSHIP_TEST

#endif

/*
 * Initializes the PC/AT console and keyboard state.
 */
void
prekern_pcat_cons_init(
	void)
{
	struct console_output_token token;
	uint64_t aligned;
	uint64_t offset;
	uint64_t pixel;
	uint64_t pixel_count;
	const struct zbl6_text_screen *record;
	int logo;
	int quiet;
	int rgbx;
	int adopted;

	/* Acquires output ownership before selecting the rendering backend. */
	token = console_output_lock();
	early_screen.version = PCAT_EARLY_SCREEN_VERSION;
	early_debug_shown = debug_hal_boot();
	framebuffer = bsp_boot_framebuffer();
	framebuffer_pixels = NULL;
	framebuffer_cursor_drawn = 0;

	/* Selects a valid firmware framebuffer large enough for the console. */
	if (framebuffer_usable(framebuffer)) {
		aligned = framebuffer->physical_base & ~0x1fffffULL;
		offset = framebuffer->physical_base - aligned;
		framebuffer_pixels = (volatile uint32_t *)(uintptr_t)
		    (ZBL6_FRAMEBUFFER_VIRTUAL_BASE + offset);
	}
	place_console_locked();

	/* What a framebuffer needs before the first character. */
	if (framebuffer_pixels != NULL) {
		early_screen_describe_locked();

		/*
		 * A quiet boot (kmsg=quiet) that names a logo (logo=PATH, which
		 * the loader has drawn and leaves among the parameters) keeps the
		 * logo: the progress block the kernel's entry drew over it is
		 * painted over, and the boot splash's spinner starts.  Each line
		 * the early console does not show turns it.
		 */
		quiet = boot_token("kmsg=quiet", 10U, 0);
		logo = boot_token("logo=", 5U, 1);
		if (quiet && logo) {
			quiet_panel_locked();
			rgbx = 0;
			if (framebuffer->format == ZBL6_FRAMEBUFFER_RGBX8888)
				rgbx = 1;
			drv_pcat_splash_start(framebuffer_pixels, framebuffer->width, framebuffer->height, framebuffer->stride, rgbx);
			console_suspended = 1;
			console_output_unlock(token);
			return;
		}

		/*
		 * A quiet boot without a logo leaves a black screen and draws
		 * nothing (the copy of the early console still has every line).
		 * The kernel's own console takes over from here, quiet as well.
		 */
		if (quiet) {
			pixel_count = (uint64_t)framebuffer->stride *
			    framebuffer->height;
			for (pixel = 0; pixel < pixel_count; pixel++)
				framebuffer_pixels[pixel] = 0;
			console_suspended = 1;
			console_output_unlock(token);
			return;
		}
	}

	/*
	 * Goes on from the loader's text screen when its record matches, else
	 * paints the screen and homes the cursor, before releasing output
	 * ownership.
	 */
	record = bsp_boot_text_screen();
	adopted = adopt_screen_locked(record);
	if (!adopted)
		reset_locked();
	console_output_unlock(token);

}

/*
 * Lays the grid of the text area on the framebuffer, or takes the 25 rows of
 * the VGA text memory when there is no framebuffer to draw on.
 */
static void
place_console_locked(
	void)
{
	int fits;

	/* The loader's grid on the framebuffer. */
	fits = 0;
	if (framebuffer != NULL && framebuffer_pixels != NULL)
		fits = drv_text_layout_make(&console_layout, framebuffer->width, framebuffer->height);
	if (fits && console_layout.columns == PCAT_CONS_COLUMNS) {
		console_surface.pixels = framebuffer_pixels;
		console_surface.width = framebuffer->width;
		console_surface.height = framebuffer->height;
		console_surface.stride = framebuffer->stride;
		console_surface.count = framebuffer->size / sizeof(uint32_t);
		console_surface.rgbx = 0;
		if (framebuffer->format == ZBL6_FRAMEBUFFER_RGBX8888)
			console_surface.rgbx = 1;
		console_rows = console_layout.rows;
		return;
	}

	/* No grid fits a framebuffer: the text memory is the screen. */
	framebuffer_pixels = NULL;
	(void)drv_text_layout_make(&console_layout, 0U, 0U);
	memset(&console_surface, 0, sizeof(console_surface));
	console_rows = PCAT_CONS_VGA_ROWS;
}

/*
 * Reports whether the firmware framebuffer is one the console can draw on:
 * at least 640x480, with a stride that holds a row, and
 * mapped memory that holds every row.
 */
static int
framebuffer_usable(
	const struct zbl6_framebuffer *candidate)
{
	/* Refuses a missing framebuffer. */
	if (candidate == NULL)
		return 0;

	/* Refuses one too small for the console. */
	if (candidate->width < PCAT_CONS_LEAST_WIDTH)
		return 0;
	if (candidate->height < PCAT_CONS_LEAST_HEIGHT)
		return 0;

	/* Refuses a stride shorter than a row. */
	if (candidate->stride < candidate->width)
		return 0;

	/* Refuses one whose rows do not fit the memory it names. */
	if ((uint64_t)candidate->stride * candidate->height >
	    candidate->size / sizeof(uint32_t))
		return 0;

	return 1;
}

/*
 * Takes the loader's text screen as the console's own: the cells, the cursor
 * and the pixels stay as the loader left them, but for the progress marks at
 * the top right and the cursor's block.  Returns 0, having changed nothing,
 * when there is no record, no framebuffer, or the record does not match what
 * the console draws.  The caller holds the output ownership and has placed
 * the grid.
 */
static int
adopt_screen_locked(
	const struct zbl6_text_screen *record)
{
	struct zbl6_text_grid grid;
	unsigned row;
	unsigned column;
	unsigned index;
	int valid;

	/* Only a framebuffer drawn with the loader's characters can go on from its screen. */
	if (record == NULL || framebuffer == NULL || framebuffer_pixels == NULL)
		return 0;
	if (!console_layout.gallant)
		return 0;

	/* Checks every field of the record against the grid the console would draw. */
	grid.scale = console_layout.scale;
	grid.columns = console_layout.columns;
	grid.rows = console_layout.rows;
	grid.left = console_layout.left;
	grid.top = console_layout.top;
	valid = zbl6_text_screen_valid(record, framebuffer, &grid);
	if (!valid)
		return 0;

	/* The default presentation, with the cursor where the loader left it. */
	current_attribute = 0x07U;
	cursor_visible = 1;
	cursor_row = record->cursor_row;
	cursor_column = record->cursor_column;

	/* The cells are the loader's characters; those past the grid are blank. */
	for (index = 0; index < PCAT_EARLY_SCREEN_CELLS; index++)
		early_screen.cells[index] = PCAT_EARLY_SCREEN_BLANK;
	for (row = 0; row < console_rows; row++) {
		for (column = 0; column < PCAT_CONS_COLUMNS; column++) {
			early_screen.cells[row * PCAT_CONS_COLUMNS + column] =
			    (uint16_t)(record->text[row][column] | ((uint16_t)current_attribute << 8));
		}
	}

	/* Removes the progress marks, then shows the cursor. */
	erase_marks_locked();
	framebuffer_cursor_drawn = 0;
	update_cursor_locked();

	/* Succeeded: the screen goes on without being painted. */
	return 1;
}

/*
 * Paints over the progress marks of the loader and the kernel's entry at the
 * top right and draws again the characters of the rows the painting reached;
 * a cell under the loader's picture stays as painted.  The screen is at least
 * 640x480.
 */
static void
erase_marks_locked(
	void)
{
	uint32_t letter;
	uint32_t paper;
	unsigned left;
	unsigned row;
	unsigned column;
	unsigned cell_top;

	/* Paints the corner the marks reach with the paper. */
	left = console_surface.width - ZBL6_PROGRESS_MARKS_WIDTH;
	drv_text_colors(0x07U, 0, &letter, &paper);
	drv_text_fill(&console_surface, left, 0U, ZBL6_PROGRESS_MARKS_WIDTH, ZBL6_PROGRESS_MARKS_HEIGHT, paper);

	/* Draws the characters of the rows that start above the painting's end. */
	for (row = 0; row < console_rows; row++) {
		cell_top = console_layout.top + row * console_layout.cell_height;
		if (cell_top >= ZBL6_PROGRESS_MARKS_HEIGHT)
			break;
		for (column = 0; column < PCAT_CONS_COLUMNS; column++) {
			/* A cell under the picture stays as painted. */
			if ((early_screen.cells[row * PCAT_CONS_COLUMNS + column] & 0xffU) == DRV_TEXT_PICTURE)
				continue;

			cell_draw_locked(row, column, 0);
		}
	}
}

/*
 * Writes into the record which framebuffer the early console draws on, or
 * zeros when it draws on none.  The caller holds the output ownership.
 */
static void
early_screen_describe_locked(
	void)
{
	/* Describes the framebuffer the cells are drawn on. */
	if (framebuffer != NULL && framebuffer_pixels != NULL) {
		early_screen.origin_x = console_layout.left;
		early_screen.origin_y = console_layout.top;
		early_screen.rows = console_layout.rows;
		early_screen.cell_width = console_layout.cell_width;
		early_screen.cell_height = console_layout.cell_height;
		early_screen.physical = framebuffer->physical_base;
		early_screen.width = framebuffer->width;
		early_screen.height = framebuffer->height;
		early_screen.stride = framebuffer->stride;
		if (framebuffer->format == ZBL6_FRAMEBUFFER_RGBX8888) {
			early_screen.rgbx = 1U;
		} else {
			early_screen.rgbx = 0U;
		}
		return;
	}

	/* Says that nothing is drawn. */
	early_screen.origin_x = 0;
	early_screen.origin_y = 0;
	early_screen.physical = 0;
	early_screen.width = 0;
	early_screen.height = 0;
	early_screen.stride = 0;
	early_screen.rgbx = 0;
	early_screen.rows = 0;
	early_screen.cell_width = 0;
	early_screen.cell_height = 0;
}

/*
 * Marks the record as being written: makes its sequence odd when it is not
 * already.  Called right after this CPU takes the output ownership, at any
 * depth, so that a reader that sees an even sequence twice has seen no
 * writer in between.  A sequence that is already odd (an outer level, or an
 * ownership abandoned in the middle of a write) stays as it is.
 */
static void
early_screen_enter_locked(
	void)
{
	uint32_t sequence;

	/* Makes the sequence odd unless it is. */
	sequence = __atomic_load_n(&early_screen.sequence, __ATOMIC_RELAXED);
	if ((sequence & 1U) == 0U) {
		__atomic_store_n(&early_screen.sequence,
		    sequence + 1U,
		    __ATOMIC_RELAXED);
	}

	/* Orders the odd sequence before the writes it announces. */
	__atomic_thread_fence(__ATOMIC_RELEASE);
}

/*
 * Publishes the cursor and whether the cells are on the screen, and makes
 * the sequence the next even value.  Called by the outermost release, before
 * the ownership is given up.
 */
static void
early_screen_leave_locked(
	void)
{
	uint32_t sequence;
	uint32_t drawn;

	/* Publishes where the next character goes. */
	__atomic_store_n(&early_screen.cursor_row, cursor_row, __ATOMIC_RELAXED);
	__atomic_store_n(&early_screen.cursor_column, cursor_column, __ATOMIC_RELAXED);

	/* Publishes whether the cells are drawn on the framebuffer. */
	drawn = 0;
	if (!console_suspended && framebuffer != NULL && framebuffer_pixels != NULL)
		drawn = 1;
	__atomic_store_n(&early_screen.drawn, drawn, __ATOMIC_RELAXED);

	/* Makes the sequence even, after everything above. */
	sequence = __atomic_load_n(&early_screen.sequence, __ATOMIC_RELAXED);
	__atomic_store_n(&early_screen.sequence,
	    (sequence | 1U) + 1U,
	    __ATOMIC_RELEASE);
}

/*
 * Reports the early console's screen to the kernel.
 */
const struct pcat_early_screen *
pcat_cons_early_screen(
	void)
{
	/* The record belongs to the console; the caller only reads it. */
	return &early_screen;
}

/*
 * Ends the quiet boot's silence of the early console: stops the splash,
 * paints the logo over and draws the tail of what the console printed, so
 * that a fatal report before the kernel's console is published is seen.  The
 * caller holds the output ownership.  It runs once; the first call clears
 * console_suspended.
 */
static void
reveal_fatal_locked(
	void)
{
	uint32_t start;
	unsigned lines;

	/* Does nothing unless the early console is suspended over a framebuffer. */
	if (!console_suspended ||
	    framebuffer == NULL ||
	    framebuffer_pixels == NULL) {
		return;
	}

	/* The reset below paints the whole screen, so no repaint follows. */
	console_fatal_painted = 1;

	/* Stops the spinner and paints the screen white over the logo. */
	drv_pcat_splash_stop();
	__atomic_store_n(&console_suspended, 0, __ATOMIC_RELEASE);
	reset_locked();

	/* A log that lost characters has no latest tail to show. */
	if (early_log.lost != 0)
		return;

	/* Finds the start of the last lines that fit above the report. */
	start = early_log.used;
	lines = 0;
	while (start > 0) {
		if (early_log.text[start - 1U] == '\n' &&
		    start != early_log.used) {
			if (lines + 1U >= console_rows - 8U)
				break;
			lines++;
		}
		start--;
	}

	/* Draws that tail without recording it again. */
	while (start < early_log.used)
		putc_locked((unsigned char)early_log.text[start++]);
}

/*
 * Paints the whole screen again from the cells, and the cursor.  The caller
 * holds the output ownership, or goes on without it in a fatal stop.  The
 * console is not suspended and draws on a framebuffer.
 */
static void
repaint_locked(
	void)
{
	uint32_t letter;
	uint32_t paper;
	unsigned row;

	/* The paper over the whole screen, then every row of cells. */
	drv_text_colors(0x07U, 0, &letter, &paper);
	drv_text_fill(&console_surface, 0U, 0U, console_surface.width, console_surface.height, paper);
	for (row = 0; row < console_rows; row++)
		drv_text_draw(&console_surface, &console_layout, row, 0U, &early_screen.cells[row * PCAT_CONS_COLUMNS], PCAT_CONS_COLUMNS, 0);

	/* The painting took the cursor's picture away. */
	framebuffer_cursor_drawn = 0;
	update_cursor_locked();
}

/*
 * Reports whether the boot parameters have a token: the whole word, or,
 * when valued is set, the word (a name and its '=') with a value after it.
 */
static int
boot_token(
	const char *word,
	unsigned word_length,
	int valued)
{
	const char *text;
	unsigned position;
	unsigned start;
	unsigned length;

	/* The parameters the loader handed over. */
	text = hal_get_arch_handoff("boot.command-line");
	if (text == NULL)
		return 0;

	/* Each space-separated token. */
	position = 0;
	while (position < KERN_BOOT_PARAMETERS_STORAGE_SIZE && text[position] != '\0') {
		/* A separator. */
		if (text[position] == ' ' || text[position] == '\t' || text[position] == '\n' || text[position] == '\r') {
			position++;
			continue;
		}

		/* The token's extent. */
		start = position;
		while (position < KERN_BOOT_PARAMETERS_STORAGE_SIZE && text[position] != '\0' && text[position] != ' ' && text[position] != '\t' && text[position] != '\n' && text[position] != '\r')
			position++;
		length = position - start;

		/* The word alone, or the word and a value. */
		if (valued && length <= word_length)
			continue;
		if (!valued && length != word_length)
			continue;
		if (text_has(text + start, word, word_length))
			return 1;
	}

	/* No such token. */
	return 0;
}

/* Reports whether the text starts with the first length bytes of the word. */
static int
text_has(
	const char *text,
	const char *word,
	unsigned length)
{
	unsigned index;

	/* Compares byte by byte. */
	for (index = 0; index < length; index++) {
		if (text[index] != word[index])
			return 0;
	}

	/* They are the same. */
	return 1;
}

/*
 * Reports whether the boot parameters ask for the HAL's diagnostic lines on
 * the screen: kmsg=console, or a kmsg.debug= list that names hal or all.
 */
static int
debug_hal_boot(
	void)
{
	const char *text;
	unsigned position;
	unsigned start;
	unsigned end;
	unsigned name;
	unsigned name_end;
	unsigned length;
	int shown;

	/* The parameters the loader handed over. */
	text = hal_get_arch_handoff("boot.command-line");
	if (text == NULL)
		return 0;

	/* Each space-separated token. */
	shown = 0;
	position = 0;
	while (position < KERN_BOOT_PARAMETERS_STORAGE_SIZE && text[position] != '\0') {
		/* A separator. */
		if (text[position] == ' ' || text[position] == '\t' || text[position] == '\n' || text[position] == '\r') {
			position++;
			continue;
		}

		/* The token's extent. */
		start = position;
		while (position < KERN_BOOT_PARAMETERS_STORAGE_SIZE && text[position] != '\0' && text[position] != ' ' && text[position] != '\t' && text[position] != '\n' && text[position] != '\r')
			position++;
		end = position;
		length = end - start;

		/* kmsg=console shows every class. */
		if (length == 12U && text_has(text + start, "kmsg=console", 12U))
			shown = 1;

		/* A kmsg.debug= list shows the classes it names. */
		if (length > 11U && text_has(text + start, "kmsg.debug=", 11U)) {
			name = start + 11U;
			while (name <= end) {
				name_end = name;
				while (name_end < end && text[name_end] != ',')
					name_end++;
				if ((name_end - name == 3U && text_has(text + name, "hal", 3U)) ||
				    (name_end - name == 3U && text_has(text + name, "all", 3U)))
					shown = 1;
				name = name_end + 1U;
			}
		}
	}

	/* Whether any of them asked for it. */
	return shown;
}

/*
 * Paints the progress panel at the top right (136x40, where the loader's
 * stages and the kernel's entry draw their blocks) over with the logo:
 * each column of the panel takes the colour just under it, so a picture
 * that covers the screen (the boot splash's sky) goes on as
 * smoothly as a plain background does.
 */
static void
quiet_panel_locked(
	void)
{
	uint32_t under;
	unsigned x;
	unsigned y;
	unsigned left;

	/* Too narrow or too short a screen has no panel. */
	if (framebuffer->width <= 137U || framebuffer->height <= 40U)
		return;

	/* Each column of the panel in the colour under it. */
	left = framebuffer->width - 136U;
	for (x = left; x < framebuffer->width; x++) {
		under = framebuffer_pixels[(uint64_t)40U * framebuffer->stride + x];
		for (y = 0; y < 40U; y++)
			framebuffer_pixels[(uint64_t)y * framebuffer->stride + x] = under;
	}
}

/*
 * Leaves the PC/AT keyboard line to the kernel-side 8042 driver.
 *
 * The early console is output only, so the HAL no longer claims IRQ1 or
 * programs the controller. drivers/isa/ps2-8042.c owns the single
 * controller and publishes both evdev devices.
 */
void
prekern_pcat_cons_irq_init(
	void)
{
	/* Keeps the legacy line quiet until the kernel driver claims it. */
	hal_irq_mask(IRQ_KEYBOARD);
}

#ifdef KERN_CONSOLE_OUTPUT_TEST
/* Disables simulated interrupts for console output serialization. */
static int
console_interrupt_disable(
	void)
{
	int enabled;

	/* Saves and disables the simulated interrupt state. */
	enabled = console_test_interrupts_enabled;
	console_test_interrupts_enabled = 0;

	/* Reports the prior simulated state. */
	return enabled;
}

/* Enables simulated interrupts after console output serialization. */
static void
console_interrupt_enable(
	void)
{
	/* Restores simulated interrupt delivery. */
	console_test_interrupts_enabled = 1;
}

/* Reports the fixture-selected physical CPU identity. */
static uint32_t
console_cpu_identity(
	void)
{
	/* Reports the current simulated CPU identity. */
	return console_test_cpu;
}

/* Reads the simulated clock, which advances by its step on every read. */
static uint64_t
console_fatal_clock(
	void)
{
	uint64_t step;

	/* Counts the read and advances the clock. */
	step = __atomic_load_n(&console_test_clock_step, __ATOMIC_RELAXED);
	(void)__atomic_add_fetch(&console_test_clock_reads, 1U, __ATOMIC_RELAXED);
	return __atomic_add_fetch(&console_test_clock_now, step, __ATOMIC_RELAXED);
}
#else
/* Disables local interrupts for console output serialization. */
static int
console_interrupt_disable(
	void)
{
	int enabled;

	/* Saves and disables the architectural interrupt state. */
	enabled = hal_irq_disable() ? 1 : 0;

	/* Reports the prior architectural state. */
	return enabled;
}

/* Enables local interrupts after console output serialization. */
static void
console_interrupt_enable(
	void)
{
	/* Restores architectural interrupt delivery. */
	hal_irq_enable();
}

/* Reads one CPUID leaf for early console identity selection. */
static void
console_cpuid(
	uint32_t leaf,
	uint32_t subleaf,
	uint32_t *eax,
	uint32_t *ebx,
	uint32_t *ecx,
	uint32_t *edx)
{
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;

	/* Executes CPUID with the requested leaf and subleaf. */
	a = leaf;
	c = subleaf;
	__asm__ volatile("cpuid"
	    : "+a"(a), "=b"(b), "+c"(c), "=d"(d));

	/* Publishes every returned register. */
	*eax = a;
	*ebx = b;
	*ecx = c;
	*edx = d;
}

/* Reads the time stamp counter for the bounded fatal wait. */
static uint64_t
console_fatal_clock(
	void)
{
	uint32_t low;
	uint32_t high;

	/* Reads the counter; a wait compares only differences on one CPU. */
	__asm__ volatile("rdtsc" : "=a"(low), "=d"(high));

	/* Reports the 64-bit counter. */
	return ((uint64_t)high << 32) | low;
}

/* Reports a physical CPU identity before per-CPU state exists. */
static uint32_t
console_cpu_identity(
	void)
{
	uint32_t eax;
	uint32_t ebx;
	uint32_t ecx;
	uint32_t edx;
	uint32_t maximum;

	/* Finds the highest standard CPUID leaf. */
	console_cpuid(0, 0, &maximum, &ebx, &ecx, &edx);

	/* Prefers the extended topology x2APIC identity. */
	if (maximum >= 0x1fU) {
		console_cpuid(0x1fU, 0, &eax, &ebx, &ecx, &edx);

		/* Reports a populated topology level. */
		if (ebx != 0)
			return edx;
	}

	/* Falls back to the legacy topology x2APIC identity. */
	if (maximum >= 0x0bU) {
		console_cpuid(0x0bU, 0, &eax, &ebx, &ecx, &edx);

		/* Reports a populated topology level. */
		if (ebx != 0)
			return edx;
	}

	/* Reads and reports the initial APIC identity. */
	console_cpuid(1, 0, &eax, &ebx, &ecx, &edx);

	/* Reports the legacy initial APIC identifier. */
	return ebx >> 24;
}
#endif

/*
 * Reports whether a fatal report may now go on without the ownership
 * another CPU holds.  Called in the wait loop; start and spins belong to the
 * caller.
 */
static int
console_fatal_wait_expired(
	uint64_t *start,
	uint32_t *spins)
{
	uint64_t now;

	/* Goes on at once when an earlier wait already ran out. */
	if (__atomic_load_n(&console_output_lockless, __ATOMIC_ACQUIRE) != 0)
		return 1;

	/* Takes the starting time on the first wait of this call. */
	if (*spins == 0)
		*start = console_fatal_clock();
	(*spins)++;

	/* Gives up after the spin count, in case the clock does not advance. */
	if (*spins >= CONSOLE_FATAL_WAIT_SPINS)
		return 1;

	/* Gives up after the time bound. */
	now = console_fatal_clock();
	return now - *start >= CONSOLE_FATAL_WAIT_TSC;
}

/* Acquires recursive console-output ownership. */
static struct console_output_token
console_output_lock(
	void)
{
	struct console_output_token token;
	uint64_t observed;
	uint64_t desired;
	uint64_t start;
	uint32_t depth;
	uint32_t owner;
	uint32_t spins;
	int acquired;

	/* Disables interrupts and identifies the non-migrating caller. */
	token.interrupts_enabled = console_interrupt_disable();
	token.unowned = 0;
	token.cpu = console_cpu_identity();
	observed = __atomic_load_n(&console_output_state, __ATOMIC_ACQUIRE);
	start = 0;
	spins = 0;

	/* Waits until the caller can acquire or recursively enter ownership. */
	for (;;) {
		depth = (uint32_t)observed;
		owner = (uint32_t)(observed >> 32);

		/* Selects a new or recursive ownership state. */
		if (depth == 0) {
			desired = ((uint64_t)token.cpu << 32) | 1U;
		} else if (owner == token.cpu) {
			/* Rejects recursion-depth overflow. */
			if (depth == UINT32_MAX)
				__builtin_trap();

			/* Extends recursive ownership by one level. */
			desired = observed + 1U;
		} else {
			/*
			 * A fatal report does not wait for ever for an owner
			 * that may have stopped; it goes on without the
			 * ownership and says so in the token.
			 */
			if (__atomic_load_n(&console_output_fatal,
			    __ATOMIC_ACQUIRE) != 0 &&
			    console_fatal_wait_expired(&start, &spins)) {
				__atomic_store_n(
					&console_output_lockless,
					1U,
					__ATOMIC_RELEASE);
				token.unowned = 1;
				return token;
			}

			/* Waits for the owner to release. */
			hal_atomic_relax();
			observed = __atomic_load_n(
				&console_output_state,
				__ATOMIC_ACQUIRE);
			continue;
		}

		/* Publishes the selected ownership state atomically. */
		acquired = __atomic_compare_exchange_n(
			&console_output_state,
			&observed,
			desired,
			0,
			__ATOMIC_ACQUIRE,
			__ATOMIC_RELAXED);
		if (acquired) {
			/* Marks the record as being written, at any depth. */
			early_screen_enter_locked();
			return token;
		}
	}
}

/* Releases one level of recursive console-output ownership. */
static void
console_output_unlock(
	struct console_output_token token)
{
	uint64_t observed;
	uint64_t desired;
	uint32_t depth;
	uint32_t owner;
	int released;

	/* Leaves the ownership alone when the output went without it. */
	if (token.unowned) {
		if (token.interrupts_enabled)
			console_interrupt_enable();
		return;
	}

	/* Reads the ownership state held by this CPU. */
	observed = __atomic_load_n(&console_output_state, __ATOMIC_RELAXED);

	/* Retries until this CPU publishes the reduced ownership depth. */
	for (;;) {
		depth = (uint32_t)observed;
		owner = (uint32_t)(observed >> 32);

		/* Rejects release by a CPU which does not own the console. */
		if (depth == 0 || owner != token.cpu)
			__builtin_trap();

		/* The outermost release publishes the record before giving up the ownership. */
		if (depth == 1U)
			early_screen_leave_locked();

		/* Selects and atomically publishes the reduced ownership depth. */
		desired = depth == 1U ? 0 : observed - 1U;
		released = __atomic_compare_exchange_n(
			&console_output_state,
			&observed,
			desired,
			0,
			__ATOMIC_RELEASE,
			__ATOMIC_RELAXED);

		/* Leaves the retry loop after publishing the new state. */
		if (released)
			break;
	}

	/* Restores interrupts only for the outermost caller which disabled them. */
	if (token.interrupts_enabled)
		console_interrupt_enable();
}

/* Draws one cell of the record on the framebuffer, its colours swapped for the cursor. */
static void
cell_draw_locked(
	unsigned row,
	unsigned column,
	int cursor)
{
	/* Nothing is drawn with no framebuffer or outside the grid. */
	if (framebuffer == NULL || framebuffer_pixels == NULL)
		return;
	if (row >= console_rows || column >= PCAT_CONS_COLUMNS)
		return;
	drv_text_draw(&console_surface, &console_layout, row, column, &early_screen.cells[row * PCAT_CONS_COLUMNS + column], 1U, cursor);
}

/* Writes one cell through the active console backend. */
static void
write_cell_locked(
	unsigned row,
	unsigned column,
	int character,
	uint8_t attribute)
{
	uint16_t cell;

	/* Ignores rendering while suspended or outside the console geometry. */
	if (console_suspended ||
	    row >= console_rows ||
	    column >= PCAT_CONS_COLUMNS) {
		return;
	}
	cell = (uint16_t)((uint8_t)character | ((uint16_t)attribute << 8));

	/* Updates the framebuffer shadow and rendered cell when available. */
	if (framebuffer != NULL && framebuffer_pixels != NULL) {
		early_screen.cells[row * PCAT_CONS_COLUMNS + column] = cell;
		cell_draw_locked(row, column, 0);

		/* A cursor's picture on this cell went with the drawing. */
		if (framebuffer_cursor_drawn &&
		    row == drawn_cursor_row &&
		    column == drawn_cursor_column)
			framebuffer_cursor_drawn = 0;

		/* Completes the framebuffer-backed write. */
		return;
	}

	/* Writes the cell directly into VGA text memory. */
	VGA_MEMORY[row * PCAT_CONS_COLUMNS + column] = cell;
}

/* Updates the cursor through the active console backend. */
static void
update_cursor_locked(
	void)
{
	unsigned position;

	/* Computes the linear VGA cursor position. */
	position = cursor_row * PCAT_CONS_COLUMNS + cursor_column;

	/* Leaves hardware state untouched while rendering is suspended. */
	if (console_suspended)
		return;

	/* Restores and redraws the framebuffer cursor when available. */
	if (framebuffer != NULL && framebuffer_pixels != NULL) {
		/* Restores the previously inverted cursor cell. */
		if (framebuffer_cursor_drawn)
			cell_draw_locked(drawn_cursor_row, drawn_cursor_column, 0);

		/* Records whether the logical cursor should be drawn. */
		framebuffer_cursor_drawn = cursor_visible &&
		    cursor_row < console_rows &&
		    cursor_column < PCAT_CONS_COLUMNS;

		/* Inverts the new cursor cell when it is visible. */
		if (framebuffer_cursor_drawn) {
			drawn_cursor_row = cursor_row;
			drawn_cursor_column = cursor_column;
			cell_draw_locked(cursor_row, cursor_column, 1);
		}

		/* Completes the framebuffer cursor update. */
		return;
	}

	/* Programs the VGA cursor shape and position. */
	asm_outb(VGA_INDEX, 0x0aU);
	asm_outb(VGA_DATA, cursor_visible ? 0x0dU : 0x20U);
	asm_outb(VGA_INDEX, 0x0eU);
	asm_outb(VGA_DATA, (uint8_t)(position >> 8));
	asm_outb(VGA_INDEX, 0x0fU);
	asm_outb(VGA_DATA, (uint8_t)position);
}

/* Clears one row of the VGA text memory using the current text attribute. */
static void
clear_row_locked(
	unsigned row)
{
	unsigned column;

	/* Ignores a suspended console and a row outside the geometry. */
	if (console_suspended || row >= console_rows)
		return;

	/* Replaces every cell in the row with a space. */
	for (column = 0; column < PCAT_CONS_COLUMNS; column++)
		VGA_MEMORY[row * PCAT_CONS_COLUMNS + column] = (uint16_t)((uint8_t)' ' | ((uint16_t)current_attribute << 8));
}

/* Resets terminal attributes, mode, cursor, and contents. */
static void
reset_locked(
	void)
{
	uint32_t letter;
	uint32_t paper;
	uint16_t blank;
	unsigned index;
	unsigned row;

	/* Restores the default terminal presentation and homes the cursor. */
	current_attribute = 0x07U;
	cursor_visible = 1;
	cursor_row = 0;
	cursor_column = 0;

	/*
	 * A framebuffer is painted whole, around the grid too, and the cells
	 * become blanks without drawing each; the text memory is cleared row by
	 * row.  A suspended console keeps both as they are.
	 */
	if (!console_suspended && framebuffer != NULL && framebuffer_pixels != NULL) {
		drv_text_colors(current_attribute, 0, &letter, &paper);
		drv_text_fill(&console_surface, 0U, 0U, console_surface.width, console_surface.height, paper);
		blank = (uint16_t)((uint8_t)' ' | ((uint16_t)current_attribute << 8));
		for (index = 0; index < PCAT_EARLY_SCREEN_CELLS; index++)
			early_screen.cells[index] = blank;
		framebuffer_cursor_drawn = 0;
	} else {
		for (row = 0; row < console_rows; row++)
			clear_row_locked(row);
	}

	/* Shows the cursor at the top. */
	update_cursor_locked();
}

/*
 * Scrolls terminal contents upward and reports the rows left free at the
 * bottom: PCAT_CONS_SCROLL_ROWS on a framebuffer, one in VGA text memory.
 */
static unsigned
scroll_locked(
	void)
{
	unsigned row;
	unsigned column;
	uint16_t blank;

	/* A suspended console keeps the screen and its cells as they are. */
	if (console_suspended)
		return 1U;

	/* Moves the framebuffer's cells, drawing those that change. */
	if (framebuffer != NULL && framebuffer_pixels != NULL) {
		/* The scroll takes the screen to show the cells, so the cursor's picture comes off first. */
		if (framebuffer_cursor_drawn) {
			cell_draw_locked(drawn_cursor_row, drawn_cursor_column, 0);
			framebuffer_cursor_drawn = 0;
		}
		blank = (uint16_t)((uint8_t)' ' | ((uint16_t)current_attribute << 8));
		drv_text_scroll(&console_surface, &console_layout, early_screen.cells, blank, PCAT_CONS_SCROLL_ROWS);
		return PCAT_CONS_SCROLL_ROWS;
	}

	/* Copies every VGA row to its predecessor. */
	for (row = 1; row < console_rows; row++) {
		/* Copies every text cell in this VGA row. */
		for (column = 0; column < PCAT_CONS_COLUMNS; column++) {
			VGA_MEMORY[(row - 1U) * PCAT_CONS_COLUMNS + column] =
			    VGA_MEMORY[row * PCAT_CONS_COLUMNS + column];
		}
	}

	/* Clears the vacated final row. */
	clear_row_locked(console_rows - 1U);

	/* Succeeded: one row is free. */
	return 1U;
}

/* Advances output to the beginning of the next terminal row. */
static void
newline_locked(
	void)
{
	unsigned moved;

	/* Advances the logical cursor and scrolls at the terminal bottom. */
	cursor_column = 0;
	if (++cursor_row >= console_rows) {
		moved = scroll_locked();
		cursor_row = console_rows - moved;
	}

	/* Publishes the advanced cursor. */
	update_cursor_locked();
}

/* Writes one printable character at the logical cursor. */
static void
put_graphic_locked(
	int character)
{
	/* Wraps a cursor already beyond the visible row. */
	if (cursor_column >= PCAT_CONS_COLUMNS)
		newline_locked();

	/* Writes the glyph and advances the logical cursor. */
	write_cell_locked(
		cursor_row,
		cursor_column++,
		character,
		current_attribute);

	/* Wraps or publishes the advanced cursor. */
	if (cursor_column >= PCAT_CONS_COLUMNS) {
		newline_locked();
	} else {
		update_cursor_locked();
	}
}

/* Interprets and writes one console byte. */
static void
putc_locked(
	int character)
{
	int printable;

	/* Handles a newline as a terminal row transition (on a quiet boot it turns the splash's spinner). */
	if (character == '\n') {
		if (console_suspended)
			drv_pcat_splash_step();
		newline_locked();
		return;
	}

	/* Handles carriage return without changing the row. */
	if (character == '\r') {
		cursor_column = 0;
		update_cursor_locked();
		return;
	}

	/* Erases one cell for a backspace operation. */
	if (character == '\b') {
		/* Moves left when the cursor is not already at column zero. */
		if (cursor_column != 0)
			cursor_column--;

		/* Erases the selected cell and publishes the updated cursor. */
		write_cell_locked(
			cursor_row,
			cursor_column,
			' ',
			current_attribute);
		update_cursor_locked();

		/* Completes the backspace operation. */
		return;
	}

	/* Expands a tab through the next eight-column boundary. */
	if (character == '\t') {
		/* Emits spaces until the cursor reaches the next tab stop. */
		do {
			put_graphic_locked(' ');
		} while ((cursor_column & 7U) != 0);

		/* Completes the expanded tab operation. */
		return;
	}

	/* Replaces non-ASCII control bytes with a visible placeholder. */
	printable = character >= 0x20 && character < 0x7f ?
	    character : '?';
	put_graphic_locked(printable);
}

/* Writes a bounded byte string while output ownership is held. */
static void
write_n_locked(
	const char *string,
	unsigned length)
{
	unsigned index;
	uint8_t byte;

	/* Starts at the first input byte. */
	index = 0;

	/* Ignores a missing input string. */
	if (string == NULL)
		return;

	/* Writes ASCII bytes and replaces each multibyte sequence once. */
	while (index < length) {
		byte = (uint8_t)string[index++];

		/* Emits ASCII directly and collapses a non-ASCII sequence. */
		if (byte < 0x80U) {
			putc_locked(byte);
		} else {
			/* Skips every continuation byte in this sequence. */
			while (index < length &&
			    ((uint8_t)string[index] & 0xc0U) == 0x80U) {
				index++;
			}

			/* Emits one placeholder for the skipped multibyte sequence. */
			putc_locked('?');
		}
	}
}

/* Switches VGA access after the permanent uncached window becomes present. */
void
pcat_cons_paging_ready(void)
{
	vga_memory = (volatile uint16_t *)((uintptr_t)AMD64_LEGACY_MMIO_BASE + 0x18000U);
}

/*
 * Forgets the early console's mapping of the boot framebuffer, which the
 * kernel's console took over and removes.  The kernel prints through its
 * own character path by then, so nothing here draws again; the pointer
 * goes under the output lock all the same, so that no late writer on any
 * path follows it into a removed mapping.
 */
void
pcat_cons_framebuffer_release(
	void)
{
	struct console_output_token token;

	token = console_output_lock();

	/* No drawing reaches the framebuffer from now on. */
	framebuffer_pixels = NULL;
	console_surface.pixels = NULL;
	framebuffer_cursor_drawn = 0;

	console_output_unlock(token);

	/* Succeeded: the early console holds no mapping of the framebuffer. */
	return;
}

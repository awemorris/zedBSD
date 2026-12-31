/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what the x86_64 early console leaves on the screen when it
 * starts: the boot logo and the spinner only on a quiet boot (kmsg=quiet)
 * whose parameters name a logo (logo=PATH), a black screen otherwise.
 *
 * It includes the real src/hal/x86_64/bsp-pcat/cons.c, whose framebuffer
 * window is moved onto an array of the test, and links the real splash.c.
 *
 * The spinner left with no mapping of the framebuffer draws nothing, and goes
 * on through the next one it gets.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bootloader/include/amd64-handoff.h"

#define SCREEN_WIDTH	1920U
#define SCREEN_HEIGHT	1080U
#define SCREEN_PIXELS	(SCREEN_WIDTH * SCREEN_HEIGHT)
#define SCREEN_LOGO	0x00406080U

static uint32_t screen[SCREEN_PIXELS];
static uint32_t second[SCREEN_PIXELS];

/* The console's window onto the framebuffer is the test's array. */
#undef ZBL6_FRAMEBUFFER_VIRTUAL_BASE
#define ZBL6_FRAMEBUFFER_VIRTUAL_BASE	((uint64_t)(uintptr_t)screen)

#include "src/hal/x86_64/bsp-pcat/cons.c"

static const char *parameters;
static struct zbl6_framebuffer description;
static uint64_t counter_now;
static int failures;

/* Stubs for what cons.c and splash.c call outside themselves. */
const unsigned char drv_pcat_vgafont16[256 * 16];
void asm_outb(uint16_t p, uint8_t v) { (void)p; (void)v; }
void (*kernel_putc)(int c);
const struct zbl6_framebuffer *bsp_boot_framebuffer(void) { return &description; }
const struct zbl6_text_screen *bsp_boot_text_screen(void) { return 0; }
void *hal_get_arch_handoff(const char *name) { (void)name; return (void *)(uintptr_t)parameters; }
void hal_irq_mask(int irq) { (void)irq; }

bool
kern_rtc_read_counter(uint64_t *counter, uint64_t *frequency)
{
	*counter = counter_now;
	*frequency = 1000U;
	return true;
}

/* Starts the console over a screen of the logo's colour with the given parameters. */
static void
start(const char *text)
{
	size_t i;

	parameters = text;
	for (i = 0; i < SCREEN_PIXELS; i++)
		screen[i] = SCREEN_LOGO;
	description.physical_base = 0x80000000ULL;
	description.width = SCREEN_WIDTH;
	description.height = SCREEN_HEIGHT;
	description.stride = SCREEN_WIDTH;
	description.format = ZBL6_FRAMEBUFFER_BGRX8888;
	description.size = SCREEN_PIXELS * 4U;
	console_suspended = 0;
	drv_pcat_splash_stop();
	prekern_pcat_cons_init();
}

static size_t
count(uint32_t value)
{
	size_t i;
	size_t n;

	n = 0;
	for (i = 0; i < SCREEN_PIXELS; i++) {
		if (screen[i] == value)
			n++;
	}
	return n;
}

static void
report(const char *name, int good)
{
	printf("%s %s\n", good ? "PASS" : "FAIL", name);
	if (!good)
		failures++;
}

/* A line nobody sees, half a second later; reports whether the screen changed. */
static int
line_changes_screen(void)
{
	static uint32_t before[SCREEN_PIXELS];

	memcpy(before, screen, sizeof(before));
	counter_now += 500U;
	putc_locked('\n');
	return memcmp(before, screen, sizeof(before)) != 0;
}

/* A quiet boot without a logo: black, and it stays black. */
static void
expect_black(const char *name, const char *text)
{
	int changed;

	start(text);
	changed = line_changes_screen();
	report(name, console_suspended && !changed && count(0U) == SCREEN_PIXELS);
}

/* A quiet boot with a logo: the logo with a few pixels of the spinner, which turns. */
static void
expect_spinner(const char *name, const char *text)
{
	size_t logo;
	int changed;

	start(text);
	logo = count(SCREEN_LOGO);
	(void)line_changes_screen();
	changed = line_changes_screen();
	report(name, console_suspended && changed && logo < SCREEN_PIXELS && logo > SCREEN_PIXELS - 128U * 128U);
}

/*
 * The spinner is left with no mapping and writes nothing, then turns on the
 * next mapping it gets and not on the old one.
 */
static void
expect_another_mapping(void)
{
	int wrote_old;
	int wrote_new;
	unsigned line;

	start("kmsg=quiet logo=logo.ppm");
	drv_pcat_splash_retarget(NULL);
	wrote_old = 0;
	for (line = 0; line < 8U; line++)
		wrote_old |= line_changes_screen();
	report("no mapping draws nothing", !wrote_old);

	memcpy(second, screen, sizeof(second));
	drv_pcat_splash_retarget(second);
	wrote_new = 0;
	for (line = 0; line < 8U; line++) {
		wrote_old |= line_changes_screen();
		wrote_new |= memcmp(second, screen, sizeof(second)) != 0;
	}
	report("the next mapping is drawn", wrote_new && !wrote_old);
}

int
main(void)
{
	/* With a logo the spinner turns over it, wherever the two names are. */
	expect_spinner("quiet with a logo", "boot0=UUID=AB logo=logo.ppm login=graphical kmsg=quiet");
	expect_spinner("quiet before the logo", "kmsg=quiet logo=boot/logo.ppm");

	/* Without one, or with a name that only resembles it, nothing is drawn. */
	expect_black("quiet without a logo", "boot0=UUID=AB login=graphical kmsg=quiet");
	expect_black("an empty logo=", "kmsg=quiet logo=");
	expect_black("logo= as a value", "rootpart=PARTLABEL=logo=x kmsg=quiet");

	/* A console that is not quiet is shown, with a logo or without. */
	start("logo=logo.ppm");
	report("a logo without quiet", !console_suspended && count(SCREEN_LOGO) == 0U);
	start("kmsg=quieter");
	report("a longer kmsg= word", !console_suspended && count(SCREEN_LOGO) == 0U);

	/* With no mapping the spinner writes nothing; given one again, it turns there. */
	expect_another_mapping();

	/* Tells the result on the last line. */
	printf("pcat-boot-splash: %s\n", failures == 0 ? "PASS" : "FAIL");
	return failures != 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of the two lines the kernel says first.
 *
 * The name comes from kern/os-name.h, the release is cut from VERSION, and
 * the years and the holder of the copyright are written here alone.  sysinst
 * finds a kernel's identification in its file by the shape "zedBSD VERSION
 * (COMMIT DATE)"; neither the format below nor its result has that shape.
 */

#include <kern/boot-banner.h>
#include <kern/kcrt.h>
#include <kern/os-name.h>

/* The version, from VERSION: the Makefile defines it on the command line. */
#ifndef ZEDBSD_VERSION
#error ZEDBSD_VERSION is not defined
#endif

/* The years of the copyright. */
#define BOOT_BANNER_YEARS "2026-2027"

/* The most bytes of a release and of the whole banner, each with its NUL. */
#define BOOT_BANNER_RELEASE_MAX 32U
#define BOOT_BANNER_MAX 160U

/* The banner, built the first time it is asked for, on the boot CPU. */
static char boot_banner[BOOT_BANNER_MAX];

/* Nonzero once a hardware layer has taken the banner to draw it. */
static int boot_banner_drawn;

/*
 * Reports the text of the banner.
 */
const char *
kern_boot_banner(
	void)
{
	char release[BOOT_BANNER_RELEASE_MAX];

	/* Builds the text the first time; it does not change after that. */
	if (boot_banner[0] == '\0') {
		kern_boot_banner_release(ZEDBSD_VERSION, release, sizeof(release));
		(void)kern_snprintf(boot_banner, sizeof(boot_banner),
		    "\n" ZEDBSD_OS_NAME " Release %s Version Generic [Compatible / IEEE Std 1003.1-2024]\n"
		    "Copyright (c) " BOOT_BANNER_YEARS ", Awe Morris.\n",
		    release);
	}

	/* The built text. */
	return boot_banner;
}

/*
 * Copies the banner's line of the system's name and release, without its line
 * break, as far as the buffer goes.  Returns its length without the NUL.
 */
size_t
kern_boot_banner_line(
	char *line,
	size_t size)
{
	const char *text;
	size_t length;

	/* A buffer that cannot hold even the NUL takes nothing. */
	if (size == 0U)
		return 0U;

	/* The line follows the empty one the banner starts with. */
	text = kern_boot_banner() + 1;
	for (length = 0U; length + 1U < size; length++) {
		if (text[length] == '\n' || text[length] == '\0')
			break;
		line[length] = text[length];
	}
	line[length] = '\0';

	/* The bytes copied. */
	return length;
}

/*
 * Reports the text for the hardware layer that is about to draw it.
 */
const char *
kern_boot_banner_for_hal(
	void)
{
	const char *text;

	/* The kernel does not draw it a second time. */
	boot_banner_drawn = 1;
	text = kern_boot_banner();
	return text;
}

/*
 * Reports whether a hardware layer drew the banner.
 */
int
kern_boot_banner_drawn(
	void)
{
	/* The mark kern_boot_banner_for_hal() left. */
	return boot_banner_drawn;
}

/*
 * Writes the release a version belongs to: what comes before its second
 * point, so that "1.0.0-beta2" is release "1.0".  A version with fewer than
 * two points is its own release.
 */
void
kern_boot_banner_release(
	const char *version,
	char *release,
	size_t size)
{
	size_t length;
	unsigned points;

	/* A buffer that cannot hold even the NUL takes nothing. */
	if (size == 0U)
		return;

	/* Copies the version up to its second point, as far as the buffer goes. */
	points = 0U;
	for (length = 0U; length + 1U < size; length++) {
		if (version[length] == '\0')
			break;
		if (version[length] == '.') {
			points++;
			if (points == 2U)
				break;
		}
		release[length] = version[length];
	}
	release[length] = '\0';
}

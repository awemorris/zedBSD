/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how an XML document's load ends: page_load_begin runs the
 * document's scripts and leaves its end to page_load_finish, as it does for an
 * HTML document, so DOMContentLoaded and load are each heard once and not
 * before the caller finishes it.  A source the XML parser cannot read is shown
 * as text and loaded at once.
 *
 *   browser-xhtml-load-host-test
 *
 * Run by tests/browser-xhtml-load-host-test.sh, which links this program with
 * the engine's objects.  Prints one line per failed check and a summary.
 */

#include "page/page.h"
#include "bind/bind.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What went wrong so far, and of how many checks. */
static unsigned checks;
static unsigned failures;

/* The top of the stack the pages' scripts may use (main's frame). */
static const void *stack_top;

static void check(int condition, const char *what);
static const char *title_of(struct page *page);
static void test_end_left_to_finish(void);
static void test_source_shown(void);

int
main(void)
{
	int error;

	stack_top = PORTABLE_FRAME_ADDRESS();
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	test_end_left_to_finish();
	test_source_shown();
	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts a check and reports it when it fails. */
static void
check(
	int condition,
	const char *what)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* The page's title, which its scripts write what they heard into. */
static const char *
title_of(
	struct page *page)
{
	static struct wb_buffer title;

	wb_buffer_release(&title);
	(void)page_title(page, &title);
	return wb_buffer_string(&title);
}

/* An XHTML document's scripts run in page_load_begin; its end waits for page_load_finish. */
static void
test_end_left_to_finish(void)
{
	static const char source[] =
	    "<html xmlns='http://www.w3.org/1999/xhtml'><head><title>none</title></head><body><script>"
	    "var seen = 'script'; document.title = seen;"
	    "document.addEventListener('DOMContentLoaded', function () { seen += ' dcl'; document.title = seen; });"
	    "addEventListener('load', function () { seen += ' load'; document.title = seen; });"
	    "</script></body></html>";
	struct page *page;
	int finish;
	int error;

	error = page_create(&page, stack_top);
	if (error != 0) {
		printf("FAIL: no page (%d)\n", error);
		exit(2);
	}
	finish = 0;
	error = page_load_begin(page, (const unsigned char *)source, sizeof(source) - 1U, "http://127.0.0.1/a.xhtml", "application/xhtml+xml", 21, &finish);
	check(error == 0, "the XHTML document loads");
	check(finish == 1, "its end is left to page_load_finish");
	check(strcmp(title_of(page), "script") == 0, "its script ran and no end event has come");
	if (finish) {
		error = page_load_finish(page);
		check(error == 0, "the end runs");
	}
	check(strcmp(title_of(page), "script dcl load") == 0, "DOMContentLoaded and load are heard once each");
	page_destroy(page);
}

/* A source the XML parser cannot read is shown as text, loaded whole. */
static void
test_source_shown(void)
{
	static char source[8192];
	struct page *page;
	size_t length;
	size_t index;
	int finish;
	int error;

	/* Elements nested past what the XML parser takes. */
	length = 0;
	for (index = 0; index < 600U; index++)
		length += (size_t)snprintf(source + length, sizeof(source) - length, "<a>");
	for (index = 0; index < 600U; index++)
		length += (size_t)snprintf(source + length, sizeof(source) - length, "</a>");
	error = page_create(&page, stack_top);
	if (error != 0) {
		printf("FAIL: no page (%d)\n", error);
		exit(2);
	}
	finish = 1;
	error = page_load_begin(page, (const unsigned char *)source, length, "http://127.0.0.1/b.xhtml", "application/xhtml+xml", 21, &finish);
	check(error == 0, "the unreadable source loads");
	check(finish == 0, "nothing is left to finish");
	page_destroy(page);
}

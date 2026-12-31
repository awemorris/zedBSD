/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The C checks of tests/browser-text-directive-host-test.sh: the fragment
 * directive (from the first ":~:" of a URL's fragment, as the Scroll To Text
 * Fragment draft says) comes off a URL, also one a redirect gave the fragment
 * of the first; a loaded page's URL is without it and its window holds it; the
 * steps of the draft's check of whether the directive may scroll, one by one;
 * and the window registry tells whether a window stands alone.  The values
 * expected are worked out from the draft, not from what the engine printed.
 */

#include "page/page.h"
#include "bind/bind.h"
#include "bind/internal.h"
#include "net/net.h"
#include "view/opener.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include <browser/browser.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const void *stack_top;
static int failures;

/* Prints one check's outcome and counts a failure. */
static void
check(
	int good,
	const char *what,
	const char *detail)
{
	/* One line per check. */
	if (good) {
		printf("PASS: %s (%s)\n", what, detail);
	} else {
		printf("FAIL: %s (%s)\n", what, detail);
		failures++;
	}
}

/* Whether two strings, either of which may be NULL, are the same. */
static int
same_text(
	const char *first,
	const char *second)
{
	/* A missing string is the same only as a missing one. */
	if (first == NULL || second == NULL)
		return first == second;
	return strcmp(first, second) == 0;
}

/* Takes the directive off a copy of url and compares both parts. */
static void
take_case(
	const char *url,
	const char *left,
	const char *directive)
{
	char *copy;
	char *taken;
	int error;

	copy = strdup(url);
	if (copy == NULL)
		exit(2);
	error = net_url_take_directive(copy, &taken);
	check(error == 0 && same_text(copy, left) && same_text(taken, directive), "take the directive", url);
	free(copy);
	free(taken);
}

/* The URL a redirect from first with a Location of next goes to, the fragment carried as HTML says, then taken apart. */
static void
redirect_case(
	const char *first,
	const char *next,
	const char *left,
	const char *directive)
{
	struct net_url from;
	struct net_url to;
	struct wb_buffer out;
	char *taken;
	int error;

	memset(&from, 0, sizeof(from));
	memset(&to, 0, sizeof(to));
	wb_buffer_init(&out);
	taken = NULL;
	error = net_url_parse(first, strlen(first), NULL, &from);
	if (error == 0)
		error = net_url_parse(next, strlen(next), &from, &to);
	if (error == 0)
		error = net_http_redirect_fragment(&from, &to);
	if (error == 0)
		error = net_url_serialize(&to, 0, &out);
	if (error == 0)
		error = net_url_take_directive((char *)out.data, &taken);
	check(error == 0 && same_text((const char *)out.data, left) && same_text(taken, directive), "after a redirect", next);
	net_url_release(&from);
	net_url_release(&to);
	wb_buffer_release(&out);
	free(taken);
}

/* A page of a response at location; the caller destroys it. */
static struct page *
open_page(
	const char *location)
{
	static const char bytes[] = "<p>text</p>";
	struct page *page;
	int error;

	error = page_create(&page, stack_top);
	if (error != 0) {
		printf("FAIL: no page (%d)\n", error);
		exit(2);
	}
	error = page_load_bytes(page, (const unsigned char *)bytes, sizeof(bytes) - 1U, location, "text/html", 9);
	check(error == 0, "the document loads", location);
	return page;
}

/* A loaded page's URL has no directive, and its window holds what it was. */
static void
load_case(
	const char *location,
	const char *left,
	const char *directive)
{
	struct page *page;
	const char *held;

	page = open_page(location);
	if (directive == NULL)
		check(page->window->text_target == NULL && bind_text_target_count(page->window) == 0U, "no record without a directive", location);
	held = NULL;
	if (page->window->text_target != NULL)
		held = page->window->text_target->arrived;
	check(same_text(page->base, left), "the page's URL", location);
	check(same_text(held, directive), "the window's directive", location);
	page_destroy(page);
}

/* One row of the check of whether a directive may scroll. */
static void
allowed_case(
	struct bind_window *window,
	const char *what,
	const char *directive,
	const char *initiator,
	int user,
	int program,
	int history,
	int alone,
	int scrollable,
	int expected)
{
	struct bind_text_arrival arrival;
	int answer;

	memset(&arrival, 0, sizeof(arrival));
	arrival.directive = directive;
	arrival.initiator = initiator;
	arrival.user = user;
	arrival.program = program;
	arrival.history = history;
	arrival.alone = alone;
	arrival.scrollable_type = scrollable;
	answer = bind_text_target_allowed(window, &arrival);
	check(answer == expected, "may it scroll", what);
}

/* The draft's steps, for a document at http://a.test/p. */
static void
test_allowed(void)
{
	struct page *page;
	struct page *file_page;
	struct bind_window *window;

	page = open_page("http://a.test/p");
	window = page->window;

	/* 1: no directive. */
	allowed_case(window, "no directive", NULL, "http://a.test", 1, 1, 0, 1, 1, 0);
	/* 3: not text. */
	allowed_case(window, "not text", "text=x", "http://a.test", 1, 1, 0, 1, 0, 0);
	/* A traversal or a reload only marks. */
	allowed_case(window, "history", "text=x", "http://a.test", 1, 1, 1, 1, 1, BIND_TEXT_MARK);
	/* 4: the program's own, whatever else. */
	allowed_case(window, "the program", "text=x", NULL, 1, 1, 0, 0, 1, BIND_TEXT_SCROLL);
	/* 2 and 5: no user's activation, even of the same origin and alone. */
	allowed_case(window, "no activation", "text=x", "http://a.test", 0, 0, 0, 1, 1, 0);
	/* 7: a user's activation from the same origin. */
	allowed_case(window, "same origin", "text=x", "http://a.test", 1, 0, 0, 0, 1, BIND_TEXT_SCROLL);
	/* Another port is another origin, and others can reach the window: refused. */
	allowed_case(window, "another port", "text=x", "http://a.test:81", 1, 0, 0, 0, 1, 0);
	/* 8: another origin, but alone; with others, refused. */
	allowed_case(window, "another origin, alone", "text=x", "http://b.test", 1, 0, 0, 1, 1, BIND_TEXT_SCROLL);
	allowed_case(window, "another origin, not alone", "text=x", "http://b.test", 1, 0, 0, 0, 1, 0);
	allowed_case(window, "no initiator, not alone", "text=x", NULL, 1, 0, 0, 0, 1, 0);
	/* 6: in a frame, even of the same origin and alone. */
	window->remote_framed = 1;
	allowed_case(window, "in a frame", "text=x", "http://a.test", 1, 0, 0, 1, 1, 0);
	window->remote_framed = 0;
	page_destroy(page);

	/* A file's origin is its own: "null" is not the origin of another "null". */
	file_page = open_page("file:///tmp/p.html");
	allowed_case(file_page->window, "opaque origins", "text=x", "null", 1, 0, 0, 0, 1, 0);
	page_destroy(file_page);
}

/* Whether the headers of a response ask for its document to load at its top. */
static void
top_case(
	const char *headers,
	int expected)
{
	int answer;

	answer = page_policy_load_at_top(headers, strlen(headers));
	check(answer == expected, "force-load-at-top", headers);
}

/* The header's values as one dictionary of Structured Fields. */
static void
test_load_at_top(void)
{
	top_case("Document-Policy: force-load-at-top\n", 1);
	top_case("document-policy: force-load-at-top=?1\n", 1);
	top_case("Document-Policy: force-load-at-top=?0\n", 0);
	top_case("Document-Policy: force-load-at-top;a=1\n", 1);
	top_case("Document-Policy: x=(1 2), force-load-at-top\n", 1);
	top_case("Document-Policy: x=\"a,b\";q, force-load-at-top\n", 1);
	top_case("Document-Policy: x=1\nDocument-Policy: force-load-at-top\n", 1);
	top_case("Document-Policy: force-load-at-top, force-load-at-top=?0\n", 0);
	top_case("Document-Policy: force-load-at-top=1\n", 0);
	top_case("Document-Policy: ,\n", 0);
	top_case("Document-Policy: force-load-at-top,\n", 0);
	top_case("Document-Policy: force-load-at-top x\n", 0);
	top_case("Permissions-Policy: force-load-at-top\n", 0);
	top_case("Content-Type: text/html\n", 0);
}

/* Nothing: the registry calls it when something waits for a window. */
static void
ring(
	void *context)
{
	(void)context;
}

/* A window stands alone until another joins its group. */
static void
test_alone(void)
{
	struct view_openers *openers;
	uint64_t number;
	int first;
	int second;
	int error;

	error = view_openers_create(&openers);
	if (error != 0)
		exit(2);
	check(opener_alone(openers, &first) == 0, "alone", "a window not entered is not told alone");
	error = opener_enter(openers, 0, ring, &first);
	check(error == 0 && opener_alone(openers, &first) == 1, "alone", "a new window");
	error = opener_enter(openers, 0, ring, &second);
	check(error == 0 && opener_alone(openers, &first) == 1, "alone", "another window of its own group");
	opener_shown(openers, &first);
	error = opener_reserve(openers, &first, &number);
	check(error == 0 && opener_alone(openers, &first) == 0, "alone", "a window it opens is in its group");
	opener_drop(openers, number);
	check(opener_alone(openers, &first) == 1, "alone", "the reservation dropped");
	opener_leave(openers, &first);
	opener_leave(openers, &second);
	view_openers_destroy(openers);
}

/* Runs the checks. */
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

	/* The first ":~:" of the fragment starts the directive; an empty one is none; outside the fragment it is nothing. */
	take_case("http://a.test/p#a:~:text=x", "http://a.test/p#a", "text=x");
	take_case("http://a.test/p#:~:text=x", "http://a.test/p#", "text=x");
	take_case("http://a.test/p#a:~:", "http://a.test/p#a", NULL);
	take_case("http://a.test/p#a:~:b:~:c", "http://a.test/p#a", "b:~:c");
	take_case("http://a.test/p:~:text=x", "http://a.test/p:~:text=x", NULL);
	take_case("http://a.test/p?q=:~:x", "http://a.test/p?q=:~:x", NULL);
	take_case("http://a.test/p", "http://a.test/p", NULL);
	take_case("data:text/html,x#:~:text=y", "data:text/html,x#", "text=y");

	/* A Location without a fragment keeps the first one's, directive and all; one with a fragment does not. */
	redirect_case("http://a.test/r#a:~:text=x", "/t", "http://a.test/t#a", "text=x");
	redirect_case("http://a.test/r#a:~:text=x", "/t#b", "http://a.test/t#b", NULL);

	/* A page's URL is without the directive, which its window keeps. */
	load_case("http://a.test/p#a:~:text=x", "http://a.test/p#a", "text=x");
	load_case("http://a.test/p#:~:text=y", "http://a.test/p#", "text=y");
	load_case("http://a.test/p#a", "http://a.test/p#a", NULL);

	test_allowed();
	test_load_at_top();
	test_alone();

	if (failures != 0) {
		printf("%d failures\n", failures);
		return 1;
	}
	printf("all C checks passed\n");
	return 0;
}

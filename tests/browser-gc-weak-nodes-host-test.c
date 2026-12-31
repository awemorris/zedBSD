/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that event targets and nodes a page has let go of are
 * collected (libbrowser): event targets that were dispatched an event, also
 * one they keep themselves, and nodes that are the keys of a WeakMap whose
 * values refer to them.  Each case makes 200 objects, puts them in a WeakSet
 * and keeps one of them.  After a collection the set has that one alone, and
 * none once it is let go of too.
 *
 * The state behind an event and behind a node is a cell that never moves, and
 * is freed only where the caller gives a cover (vm/gc.h), as the browser does
 * at the end of a callback and of a round.  vm_heap_collect gives none: it
 * keeps every such cell, reached or not, with all that it refers to, so that
 * what is counted after it says nothing of a leak.
 *
 *   browser-gc-weak-nodes-host-test FONT
 *
 * Built and run by tests/browser-gc-weak-nodes-host-test.sh.  Prints a line
 * for each case that fails; the last line is "collected: PASS" or
 * "collected: FAIL".
 */

#include "bind/internal.h"
#include "js/builtin.h"
#include "js/js.h"
#include "page/page.h"

#include <stdio.h>
#include <string.h>

/* The scan of the stack of the older heap may keep a few more. */
#if VM_HEAP_NEW
#define STRAGGLERS	0U
#else
#define STRAGGLERS	8U
#endif

/* The number of a case whose set could not be read. */
#define UNREAD		100000U

/* A case: its name, and what makes one object, which it leaves in o. */
struct weak_case {
	const char *name;
	const char *make;
};

/* map is a WeakMap of the page's. */
static const struct weak_case cases[] = {
	{ "target", "o = new EventTarget(); o.dispatchEvent(new Event('x'));" },
	{ "target that keeps the event", "o = new EventTarget(); o.addEventListener('x', function (e) { this.event = e; }); o.dispatchEvent(new CustomEvent('x', { detail: o }));" },
	{ "signal", "o = new AbortController().signal; o.dispatchEvent(new Event('abort'));" },
	{ "animation", "o = new Animation(); o.dispatchEvent(new Event('finish'));" },
	{ "element that keeps the event", "o = document.createElement('p'); o.addEventListener('x', function (e) { this.event = e; }); o.dispatchEvent(new Event('x'));" },
	{ "element as a key", "o = document.createElement('p'); map.set(o, { node: o });" },
	{ "element taken out", "o = document.createElement('p'); document.body.appendChild(o); map.set(o, { node: o }); o.remove();" },
	{ "element of a tree taken out", "var tree = document.createElement('div'); o = document.createElement('p'); tree.appendChild(o); document.body.appendChild(tree);"
	  " map.set(o, { node: tree }); map.set(tree, { node: o }); tree.remove();" },
	{ "text", "o = document.createTextNode('x'); map.set(o, { node: o });" },
	{ "fragment", "o = document.createDocumentFragment(); o.appendChild(document.createElement('p')); map.set(o, { node: o });" },
	{ "shadow root", "o = document.createElement('p').attachShadow({ mode: 'open' }); map.set(o, { node: o, host: o.host });" },
	{ "document", "o = document.implementation.createHTMLDocument(''); map.set(o, { node: o });" }
};

/* The page around what a case makes. */
static const char page_format[] =
    "<!doctype html><html><body><script>"
    "var set = new WeakSet(), map = new WeakMap(), kept;"
    "(function () { for (var i = 0; i < 200; i++) (function () { var o; %s set.add(o); if (i === 100) kept = o; })(); })();"
    "</script></body></html>";

/* Runs a line of script in the page. */
static int
run(
	struct page *page,
	const char *source,
	vm_value *result)
{
	struct js_syntax_error syntax;
	uint16_t units[64];
	size_t length;

	for (length = 0; source[length] != '\0' && length < sizeof(units) / sizeof(units[0]); length++)
		units[length] = (uint16_t)(unsigned char)source[length];
	return js_run_script(page->realm, units, length, 0U, result, &syntax);
}

/* Collects as the end of a round does, and counts what the set has then. */
static unsigned
count_collected(
	struct page *page)
{
	struct vm_cover cover;
	vm_value set;
	vm_value key;
	vm_value value;
	uint32_t index;
	unsigned count;
	int error;

	cover = vm_cover_task_begin(page->heap);
	vm_heap_collect_covered(page->heap, cover);
	vm_cover_task_end(page->heap, cover);
	error = run(page, "set", &set);
	if (error != 0)
		return UNREAD;
	index = 0U;
	count = 0U;
	while (js_collection_step(set, &index, &key, &value))
		count++;
	return count;
}

/* Runs a case: 1 when all but the kept one went, and then that one. */
static int
run_case(
	const struct weak_case *one,
	const char *font)
{
	struct text_font_paths paths;
	struct page *page;
	char source[1024];
	vm_value result;
	unsigned kept;
	unsigned left;
	int error;

	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error != 0) {
		printf("FAIL %s: page_create %d\n", one->name, error);
		return 0;
	}
	memset(&paths, 0, sizeof(paths));
	paths.sans = font;
	paths.mono = font;
	paths.fallback = font;
	snprintf(source, sizeof(source), page_format, one->make);
	error = page_open_fonts(page, &paths);
	if (error == 0)
		error = page_load_html(page, (const unsigned char *)source, strlen(source));
	kept = count_collected(page);
	if (error == 0)
		error = run(page, "kept = null;", &result);
	left = count_collected(page);
	page_destroy(page);

	if (error != 0 || kept < 1U || kept > 1U + STRAGGLERS || left > STRAGGLERS) {
		printf("FAIL %s: error %d, %u left of 200 with one kept, %u with none\n", one->name, error, kept, left);
		return 0;
	}
	return 1;
}

int
main(
	int argc,
	char **argv)
{
	size_t index;
	int passed;
	int ok;

	if (argc < 2) {
		fprintf(stderr, "usage: %s FONT\n", argv[0]);
		return 2;
	}
	passed = 1;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		ok = run_case(&cases[index], argv[1]);
		if (!ok)
			passed = 0;
	}
	printf("collected: %s\n", passed ? "PASS" : "FAIL");
	return passed ? 0 : 1;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that IntersectionObserver and ResizeObserver do not keep
 * the elements they watch (libbrowser), and that what they watch and are to
 * report survives the collector.  Each case loads a page into a view on the
 * caller's thread; a click runs the page's next step, and the collector is
 * run between the steps (or at every allocation, for the cases that say so).
 *
 *   browser-observer-weak-host-test DIR [CASE]
 *
 * Run from the repository's root by tests/browser-observer-weak-host-test.sh,
 * which builds the engine first and links this program with the engine's
 * objects (the cases read the engine's heap and the windows' counts, which
 * the library does not export).  DIR takes the pages; CASE runs that case
 * alone.  Prints one line per failed check and a summary.
 */

#include "bind/internal.h"
#include "page/page.h"

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The elements of the case that counts what the collector frees. */
#define ELEMENTS	100

/* What that many stragglers a conservative scan of the stack may keep are allowed. */
#define STRAGGLERS	10U

/* One page's view and how many steps it was asked to take. */
struct test_page {
	struct browser_view *view;
	unsigned steps;
};

/* The checks made and failed, over all the cases. */
static unsigned checks;
static unsigned failures;

/* The fonts and the directory of the pages, the same for every case. */
static struct browser_fonts fonts;
static const char *directory;

/* What every page begins with: its steps, run one per click, and a way to make an element. */
static const char preamble[] =
    "<!DOCTYPE html><html><body style=\"margin:0\"><div id=\"root\"></div>\n"
    "<script>\n"
    "var root = document.getElementById('root'), steps = [], step = 0, log = [], armed = false;\n"
    "document.addEventListener('click', function () { var next = steps[step]; step++; if (next) next(); });\n"
    "function box(id, width) { var d = document.createElement('div'); d.id = id; d.style.cssText = 'height:5px;width:' + width + 'px'; return d; }\n"
    "function junk() { var made = []; for (var i = 0; i < 300; i++) made.push({ i: i, s: 'j' + i }); return made.length; }\n";

/* Elements watched by shared observers and by ones whose callback holds them, then taken out without unobserve. */
static const char page_collect[] =
    "var seen = { resize: 0, intersection: 0 };\n"
    "var shared_resize = new ResizeObserver(function (e) { seen.resize += e.length; });\n"
    "var shared_intersection = new IntersectionObserver(function (e) { seen.intersection += e.length; });\n"
    "var shared_mutation = new MutationObserver(function () {});\n"
    "function one(i) {\n"
    "  var el = box('e' + i, 20);\n"
    "  el.payload = []; for (var j = 0; j < 200; j++) el.payload.push({ j: j });\n"
    "  root.appendChild(el);\n"
    "  shared_resize.observe(el); shared_intersection.observe(el); shared_mutation.observe(el, { attributes: true });\n"
    "  new ResizeObserver(function () { el.payload.length; }).observe(el);\n"
    "  new IntersectionObserver(function () { el.payload.length; }).observe(el);\n"
    "  new MutationObserver(function () { el.payload.length; }).observe(el, { attributes: true });\n"
    "}\n"
    "steps.push(function () { for (var i = 0; i < 100; i++) one(i); });\n"
    "steps.push(function () { root.textContent = ''; });\n"
    "steps.push(function () { document.title = 'resize=' + seen.resize + ' intersection=' + seen.intersection; });\n";

/* Watched elements that stay, in the document or in a script's hand, with no reference to their observers. */
static const char page_keep[] =
    "function resized(entries) { entries.forEach(function (e) { log.push(e.target.id + ':' + e.contentRect.width); }); }\n"
    "function seen(entries) { entries.forEach(function (e) { log.push('seen-' + e.target.id + ':' + e.isIntersecting); }); }\n"
    "var held;\n"
    "steps.push(function () {\n"
    "  root.appendChild(box('a', 50));\n"
    "  new ResizeObserver(resized).observe(document.getElementById('a'));\n"
    "  held = box('h', 60);\n"
    "  new ResizeObserver(resized).observe(held);\n"
    "  new IntersectionObserver(seen).observe(held);\n"
    "});\n"
    "steps.push(function () { document.getElementById('a').style.width = '70px'; root.appendChild(held); });\n"
    "steps.push(function () { document.title = log.join(' '); });\n";

/*
 * A ResizeObserver served after another one, whose first target is one that
 * the first callback drops: the collector meets it while the entries of the
 * later ones are being made.
 */
static const char page_serving_resize[] =
    "var holder, first, a, b, c;\n"
    "var one = new ResizeObserver(function () { junk(); if (armed) holder = null; });\n"
    "var two = new ResizeObserver(function (entries) {\n"
    "  var said = entries.map(function (e) { return e.target.id + ':' + e.contentRect.width; }).join(',');\n"
    "  if (armed) log.push(said);\n"
    "});\n"
    "steps.push(function () {\n"
    "  first = box('x', 10); a = box('a', 30); b = box('b', 31); c = box('c', 32);\n"
    "  root.append(first, a, b, c);\n"
    "  one.observe(first);\n"
    "  holder = box('dead', 0); two.observe(holder); two.observe(a); two.observe(b); two.observe(c);\n"
    "});\n"
    "steps.push(function () { armed = true; first.style.width = '11px'; a.style.width = '101px'; b.style.width = '102px'; c.style.width = '103px'; });\n"
    "steps.push(function () { document.title = log.join(' / '); });\n";

/* The same for an IntersectionObserver, whose first target is dropped just before the update that measures it. */
static const char page_serving_intersection[] =
    "var holder, a, b, c;\n"
    "var watch = new IntersectionObserver(function (entries) {\n"
    "  var said = entries.map(function (e) { return e.target.id + ':' + e.isIntersecting; }).join(',');\n"
    "  if (armed) log.push(said);\n"
    "});\n"
    "steps.push(function () {\n"
    "  a = box('a', 30); b = box('b', 31); c = box('c', 32);\n"
    "  a.style.display = b.style.display = c.style.display = 'none';\n"
    "  root.append(a, b, c);\n"
    "  holder = box('dead', 0); watch.observe(holder); watch.observe(a); watch.observe(b); watch.observe(c);\n"
    "});\n"
    "steps.push(function () { setTimeout(function () { armed = true; a.style.display = b.style.display = c.style.display = 'block'; holder = null; }, 5); });\n"
    "steps.push(function () { document.title = log.join(' / '); });\n";

/* A callback that collects and unobserves while other observers still wait to be told. */
static const char page_callback[] =
    "var boxes = [], observers = [], held = [];\n"
    "function tell(entries) { if (armed) entries.forEach(function (e) { log.push(e.target.id + ':' + e.contentRect.width); }); }\n"
    "observers.push(new ResizeObserver(function (entries) {\n"
    "  if (!armed) return;\n"
    "  junk();\n"
    "  observers[1].unobserve(boxes[1]); boxes[1].remove(); boxes[1] = null;\n"
    "  observers[2].unobserve(boxes[3]); boxes[3].remove(); boxes[3] = null;\n"
    "  held = null;\n"
    "  junk();\n"
    "}));\n"
    "observers.push(new ResizeObserver(tell));\n"
    "observers.push(new ResizeObserver(tell));\n"
    "steps.push(function () {\n"
    "  for (var i = 0; i < 6; i++) { boxes.push(box('b' + i, 40 + i)); root.appendChild(boxes[i]); }\n"
    "  observers[0].observe(boxes[0]);\n"
    "  held = [box('gone', 0)]; observers[1].observe(held[0]);\n"
    "  observers[1].observe(boxes[1]); observers[1].observe(boxes[2]);\n"
    "  observers[2].observe(boxes[3]); observers[2].observe(boxes[4]); observers[2].observe(boxes[5]);\n"
    "});\n"
    "steps.push(function () { armed = true; for (var i = 0; i < 6; i++) boxes[i].style.width = (200 + i) + 'px'; });\n"
    "steps.push(function () { document.title = log.join(' '); });\n";

/*
 * A record that waits to be delivered keeps its target: the first observer,
 * told first in the same delivery, drops the second's target and collects.
 */
static const char page_record[] =
    "var holder, other;\n"
    "var first = new IntersectionObserver(function () {\n"
    "  if (armed && holder) { holder.remove(); holder = null; junk(); log.push('dropped'); }\n"
    "});\n"
    "var watch = new IntersectionObserver(function (entries) {\n"
    "  if (armed) entries.forEach(function (e) { log.push('got:' + e.target.id + ':' + e.target.payload.value + ':' + e.isIntersecting); });\n"
    "});\n"
    "steps.push(function () {\n"
    "  other = box('o', 10); holder = box('rec', 30); holder.payload = { value: 7 };\n"
    "  root.append(other, holder);\n"
    "  first.observe(other); watch.observe(holder);\n"
    "});\n"
    "steps.push(function () { armed = true; other.style.display = 'none'; holder.style.display = 'none'; });\n"
    "steps.push(function () { document.title = log.join(' '); });\n";

/*
 * Observers across a frame (about:blank, filled by the page): the frame's own
 * script watches an element of its document, one of the page's observers
 * watches another, one listed on the frame's window watches an element of the
 * page's, one made by the frame is listed on the page's window; then the
 * frame goes.
 */
static const char page_frame[] =
    "function say(name) { return function (entries) { entries.forEach(function (e) { log.push(name + ':' + e.target.id + ':' + e.contentRect.width); }); }; }\n"
    "var frame = document.createElement('iframe'), mine = new ResizeObserver(say('mine')), cross = new ResizeObserver(say('cross')), p, q;\n"
    "root.appendChild(frame);\n"
    "steps.push(function () {\n"
    "  var w = frame.contentWindow, inner, theirs;\n"
    "  inner = w.document.createElement('div'); inner.id = 'in'; inner.style.cssText = 'width:30px;height:5px'; w.document.body.appendChild(inner);\n"
    "  w.eval('new ResizeObserver(function () {}).observe(document.getElementById(\"in\")); new IntersectionObserver(function () {}).observe(document.getElementById(\"in\"));');\n"
    "  p = box('p', 20); q = box('q', 40); root.append(p, q);\n"
    "  mine.observe(inner);\n"
    "  w.ResizeObserver.prototype.observe.call(cross, p);\n"
    "  theirs = new w.ResizeObserver(say('theirs'));\n"
    "  ResizeObserver.prototype.observe.call(theirs, q);\n"
    "});\n"
    "steps.push(function () { frame.remove(); frame = null; junk(); });\n"
    "steps.push(function () { cross.observe(p); mine.observe(p); p.style.width = '25px'; q.style.width = '45px'; });\n"
    "steps.push(function () { p.remove(); q.remove(); p = q = null; });\n"
    "steps.push(function () { document.title = log.join(' '); });\n";

/*
 * A listed observer whose targets another window's functions name (the
 * frame's): one the collector frees, one taken back, then all of them.
 */
static const char page_cross[] =
    "function say(name) { return function (entries) { entries.forEach(function (e) { log.push(name + ':' + e.target.id + ':' + e.contentRect.width); }); }; }\n"
    "var frame = document.createElement('iframe'), mine = new ResizeObserver(say('mine')), other, p;\n"
    "root.appendChild(frame);\n"
    "steps.push(function () {\n"
    "  p = box('p', 20); root.append(p); mine.observe(p);\n"
    "  other = frame.contentWindow.ResizeObserver.prototype;\n"
    "  other.observe.call(mine, box('dead', 0));\n"
    "});\n"
    "steps.push(function () { junk(); });\n"
    "steps.push(function () { p.style.width = '25px'; });\n"
    "steps.push(function () { document.title = log.join(' '); });\n"
    "steps.push(function () { other.unobserve.call(mine, p); });\n"
    "steps.push(function () { mine.observe(p); other.disconnect.call(mine); });\n";

/* Elements observed and taken out, with no other reference, before the update that is to report them. */
static const char page_unreported[] =
    "var seen = { resize: 0, intersection: 0 };\n"
    "var sizes = new ResizeObserver(function (e) { seen.resize += e.length; });\n"
    "var meets = new IntersectionObserver(function (e) { seen.intersection += e.length; });\n"
    "function one(i) { var el = box('u' + i, 20); root.appendChild(el); sizes.observe(el); meets.observe(el); el.remove(); }\n"
    "steps.push(function () { for (var i = 0; i < 20; i++) one(i); });\n"
    "steps.push(function () { document.title = 'resize=' + seen.resize + ' intersection=' + seen.intersection; });\n";

/* Counts a check, and says one that failed. */
static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* The engine's page of a view: the view's record begins with it (view/view.c). */
static struct page *
page_of(const struct browser_view *view)
{
	return *(struct page *const *)view;
}

/* Brings the page to rest, with a clock that goes on from step to step. */
static void
settle(struct test_page *page)
{
	int error;

	error = browser_view_settle(page->view, 1000.0 * (double)(page->steps + 1U), BROWSER_SETTLE_LAYOUT);
	check(error == 0, "view: settled");
}

/* Writes a case's page, loads it in a view of its own and brings it to rest. */
static int
open_page(struct test_page *page, const char *name, const char *body)
{
	struct browser_view_options options;
	char path[1024];
	FILE *file;
	int error;

	memset(page, 0, sizeof(*page));
	snprintf(path, sizeof(path), "%s/%s.html", directory, name);
	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "%s%s</script></body></html>\n", preamble, body);
	if (fclose(file) != 0)
		return -1;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_CALLER;
	error = browser_view_create(&options, &page->view);
	if (error != 0)
		return error;
	error = browser_view_load(page->view, path);
	if (error != 0)
		return error;
	settle(page);
	return 0;
}

/* Runs the page's next step with a click and brings the page to rest; stress: the collector runs at every allocation meanwhile. */
static void
next_step(struct test_page *page, int stress)
{
	if (stress)
		vm_heap_set_stress(page_of(page->view)->heap, 1);
	(void)browser_view_pointer_button(page->view, 700.0f, 500.0f, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(page->view, 700.0f, 500.0f, BROWSER_BUTTON_PRIMARY, 0, 0);
	page->steps++;
	settle(page);
	if (stress)
		vm_heap_set_stress(page_of(page->view)->heap, 0);
}

/* Collects twice: what the first one finalizes lets go of more. */
static void
collect(const struct test_page *page)
{
	struct vm_heap *heap;
	struct vm_cover cover;

	heap = page_of(page->view)->heap;
	cover = vm_cover_task_begin(heap);
	vm_heap_collect_covered(heap, cover);
	vm_heap_collect_covered(heap, cover);
	vm_cover_task_end(heap, cover);
}

/* The page's title, which a step set. */
static const char *
title(const struct test_page *page)
{
	const char *text;

	text = browser_view_title(page->view);
	return text != NULL ? text : "";
}

/* Whether the title has the words. */
static void
check_said(const struct test_page *page, const char *words, const char *what)
{
	if (strstr(title(page), words) == NULL) {
		printf("title: %s\n", title(page));
		check(0, what);
		return;
	}
	check(1, what);
}

/* Whether the title is exactly the words. */
static void
check_title(const struct test_page *page, const char *words, const char *what)
{
	if (strcmp(title(page), words) != 0) {
		printf("title: %s\n", title(page));
		check(0, what);
		return;
	}
	check(1, what);
}

/* Watched elements that leave the document and every script's hand are freed, with what only watched them. */
static void
test_collect(void)
{
	struct test_page page;
	struct bind_window *window;
	struct vm_heap_stats before;
	struct vm_heap_stats after;

	if (open_page(&page, "collect", page_collect) != 0) {
		check(0, "collect: the page was loaded");
		return;
	}
	window = page_of(page.view)->window;
	collect(&page);
	vm_heap_stats(page_of(page.view)->heap, &before);

	next_step(&page, 0);
	check(window->resize_count == 2U * ELEMENTS, "collect: every element is watched for its size");
	check(window->intersection_count == 2U * ELEMENTS, "collect: every element is watched for its intersection");

	next_step(&page, 0);
	collect(&page);
	vm_heap_stats(page_of(page.view)->heap, &after);
	printf("collect: watched after removal: resize %zu, intersection %zu, listed %zu; live cells %zu -> %zu; minor collections %zu\n",
	    window->resize_count, window->intersection_count, window->layout_pending.count, before.live_cells, after.live_cells,
	    vm_heap_minor_collections(page_of(page.view)->heap));
	check(window->resize_count <= STRAGGLERS, "collect: the removed elements are not watched for their size");
	check(window->intersection_count <= STRAGGLERS, "collect: the removed elements are not watched for their intersection");
	check(window->layout_pending.count <= STRAGGLERS, "collect: the observers that only they kept are off the list");
	check(after.live_cells < before.live_cells + ELEMENTS * 200U / 4U, "collect: the removed elements were freed");

	next_step(&page, 0);
	check_said(&page, "resize=200 intersection=200", "collect: the shared observers told of every element");
	browser_view_destroy(page.view);
}

/* Elements that are in the document, or that a script holds, are still reported. */
static void
test_keep(void)
{
	struct test_page page;

	if (open_page(&page, "keep", page_keep) != 0) {
		check(0, "keep: the page was loaded");
		return;
	}
	next_step(&page, 0);
	collect(&page);
	next_step(&page, 0);
	collect(&page);
	next_step(&page, 0);
	check_said(&page, "a:70", "keep: the element in the document is reported");
	check_said(&page, "h:60", "keep: the element a script held is reported once it is in the document");
	check_said(&page, "seen-h:true", "keep: the element a script held is seen");
	browser_view_destroy(page.view);
}

/* A collection while entries are made does not move the targets still to be made. */
static void
test_serving(void)
{
	struct test_page page;

	if (open_page(&page, "serving-resize", page_serving_resize) != 0) {
		check(0, "serving: the page was loaded");
		return;
	}
	next_step(&page, 0);
	next_step(&page, 1);
	next_step(&page, 0);
	check_title(&page, "a:101,b:102,c:103", "serving: each size is told once, to the right element");
	browser_view_destroy(page.view);

	if (open_page(&page, "serving-intersection", page_serving_intersection) != 0) {
		check(0, "serving: the second page was loaded");
		return;
	}
	next_step(&page, 0);
	next_step(&page, 1);
	next_step(&page, 0);
	check_title(&page, "a:true,b:true,c:true", "serving: each intersection is told once, to the right element");
	browser_view_destroy(page.view);
}

/* A callback that collects and unobserves leaves the rest told rightly. */
static void
test_callback(void)
{
	struct test_page page;

	if (open_page(&page, "callback", page_callback) != 0) {
		check(0, "callback: the page was loaded");
		return;
	}
	next_step(&page, 0);
	next_step(&page, 1);
	next_step(&page, 0);
	check_title(&page, "b2:202 b4:204 b5:205", "callback: the rest is told, with its size");
	browser_view_destroy(page.view);
}

/* A record's target is alive when the record is delivered. */
static void
test_record(void)
{
	struct test_page page;

	if (open_page(&page, "record", page_record) != 0) {
		check(0, "record: the page was loaded");
		return;
	}
	next_step(&page, 0);
	collect(&page);
	next_step(&page, 1);
	next_step(&page, 0);
	check_title(&page, "dropped got:rec:7:false", "record: the dropped target comes with its record");
	browser_view_destroy(page.view);
}

/* A frame that goes leaves no observer pointing at its window. */
static void
test_frame(void)
{
	struct test_page page;
	struct bind_window *window;

	if (open_page(&page, "frame", page_frame) != 0) {
		check(0, "frame: the page was loaded");
		return;
	}
	window = page_of(page.view)->window;
	next_step(&page, 0);
	collect(&page);
	next_step(&page, 0);
	collect(&page);
	collect(&page);
	next_step(&page, 0);
	collect(&page);
	next_step(&page, 0);
	collect(&page);
	collect(&page);
	check(window->layout_pending.count <= 2U, "frame: the observers of the removed elements are off the list");
	next_step(&page, 0);
	check_said(&page, "mine:p:25", "frame: the page's observer tells after the frame went");
	check_said(&page, "cross:p:25", "frame: the observer the frame's window had listed tells on the page's");
	check_said(&page, "theirs:q:45", "frame: the frame's observer listed on the page's window still tells");
	browser_view_destroy(page.view);
}

/* The window that lists an observer counts its targets, whichever window's functions name them. */
static void
test_cross(void)
{
	struct test_page page;
	struct bind_window *window;

	if (open_page(&page, "cross", page_cross) != 0) {
		check(0, "cross: the page was loaded");
		return;
	}
	window = page_of(page.view)->window;
	next_step(&page, 0);
	check(window->resize_count == 2U, "cross: both targets are counted on the page's window");
	collect(&page);
	next_step(&page, 0);
	collect(&page);
	check(window->resize_count == 1U, "cross: the living target is still counted");
	next_step(&page, 0);
	next_step(&page, 0);
	check_said(&page, "mine:p:25", "cross: the living target is told of");
	next_step(&page, 0);
	check(window->resize_count == 0U, "cross: a target taken back leaves the count");
	next_step(&page, 0);
	check(window->resize_count == 0U, "cross: a disconnection leaves no count");
	browser_view_destroy(page.view);
}

/* A target is kept until its first report, and only until then. */
static void
test_unreported(void)
{
	struct test_page page;
	struct bind_window *window;

	if (open_page(&page, "unreported", page_unreported) != 0) {
		check(0, "unreported: the page was loaded");
		return;
	}
	window = page_of(page.view)->window;

	/* The step runs and the collector follows it, before the page's next update. */
	(void)browser_view_pointer_button(page.view, 700.0f, 500.0f, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(page.view, 700.0f, 500.0f, BROWSER_BUTTON_PRIMARY, 0, 0);
	collect(&page);
	page.steps++;
	settle(&page);
	next_step(&page, 0);
	check_title(&page, "resize=20 intersection=20", "unreported: every target is reported once");
	collect(&page);
	check(window->resize_count <= 2U, "unreported: the reported targets are not kept for their size");
	check(window->intersection_count <= 2U, "unreported: the reported targets are not kept for their intersection");
	browser_view_destroy(page.view);
}

int
main(int argc, char **argv)
{
	static const struct {
		const char *name;
		void (*run)(void);
	} cases[] = {
		{ "collect", test_collect },
		{ "keep", test_keep },
		{ "serving", test_serving },
		{ "callback", test_callback },
		{ "record", test_record },
		{ "frame", test_frame },
		{ "cross", test_cross },
		{ "unreported", test_unreported }
	};
	unsigned index;
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-observer-weak-host-test DIR [CASE]\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	directory = argv[1];
	setenv("XDG_DATA_HOME", directory, 1);
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		if (argc > 2 && strcmp(argv[2], cases[index].name) != 0)
			continue;
		cases[index].run();
	}

	printf("browser-observer-weak-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

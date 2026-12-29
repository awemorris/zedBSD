/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the text an input method is told around the caret of an editing
 * host (contenteditable): the run of its block, without what it composes, with
 * a no-break space as a space, and none while something is selected.  The
 * expected values are worked out by hand from the page (こうえん is 12 bytes).
 * Links the engine's library (libbrowser.so built for Linux).
 *
 *   browser-editing-ime-context-host-test DIRECTORY
 */

#include <browser/browser.h>

/* The threads the program gives the engine, linked from the browser's shell. */
const struct browser_threads *shell_threads(void);

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int test_passed;
static int test_failed;

static void
check(int ok, const char *name)
{
	if (ok)
		test_passed++;
	else
		test_failed++;
	printf("%s %s\n", ok ? "ok" : "FAIL", name);
}

static void
wake(void *context)
{
	(void)context;
}

/* A view of the threading asked, with a page of the source written to a file. */
static struct browser_view *
page(const char *directory, const char *name, const char *source, int threading, const void *stack)
{
	static struct browser_fonts fonts = {
		"userland/desktop/fonts/mahora/Mahora-Regular.ttf",
		"userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf",
		"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf",
		"userland/desktop/fonts/mahora/Mahora-Bold.ttf",
		"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
	};
	static struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_view *view;
	char path[1024];
	FILE *file;
	int error;

	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	fputs(source, file);
	fclose(file);

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack;
	options.width = 640U;
	options.height = 480U;
	options.fetch = threading == BROWSER_THREADING_OWN ? BROWSER_FETCH_BACKGROUND : BROWSER_FETCH_AT_ONCE;
	options.wake = wake;
	options.frame_wake = wake;
	options.threading = threading;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("browser_view_create: %d\n", error);
		exit(2);
	}

	(void)browser_view_focus(view, 1);
	error = browser_view_load(view, path);
	if (error == 0)
		error = browser_view_settle(view, 5.0, 0U);
	if (error != 0) {
		printf("load: %d\n", error);
		exit(2);
	}
	browser_view_process(view);
	return view;
}

/* Whether the context told is this text and caret. */
static int
context_is(struct browser_view *view, const char *text, size_t cursor)
{
	char told[4096];
	size_t at;
	int purpose;
	unsigned hints;
	int known;

	known = browser_view_text_context(view, told, sizeof(told), &at, &purpose, &hints);
	return known && strcmp(told, text) == 0 && at == cursor;
}


/* The start of every page: a host h, and a script that puts the caret at place(node, offset). */
#define HEAD "<!doctype html><meta charset=\"utf-8\">"
#define PLACE "function place(n,o){h.focus();getSelection().collapse(n,o);}"

/* A view with a host of the content, the caret where the script says. */
static struct browser_view *
host(const char *directory, const char *name, const char *content, const char *script, const void *stack)
{
	static char source[1 << 21];

	snprintf(source, sizeof(source), HEAD "<div id=\"h\" contenteditable>%s</div><script>var h=document.getElementById('h');" PLACE "%s</script>",
		 content, script);
	return page(directory, name, source, BROWSER_THREADING_CALLER, stack);
}

/* Checks the context of a page that is destroyed after. */
static void
expect(struct browser_view *view, const char *text, size_t cursor, const char *name)
{
	char told[8192];
	size_t at = 0;
	int purpose;
	unsigned hints;
	int known;

	known = browser_view_text_context(view, told, sizeof(told), &at, &purpose, &hints);
	if (!known || strcmp(told, text) != 0 || at != cursor)
		printf("  got known=%d text=\"%.80s\" cursor=%zu\n", known, told, at);
	check(known && strcmp(told, text) == 0 && at == cursor, name);
	browser_view_destroy(view);
}

/* The milliseconds one call for the context takes, the best of five. */
static double
context_time(struct browser_view *view, size_t *cursor, size_t *length)
{
	char told[8192];
	int purpose;
	unsigned hints;
	struct timespec from, to;
	double best = 1e9;
	double took;
	int i;

	for (i = 0; i < 5; i++) {
		(void)clock_gettime(CLOCK_MONOTONIC, &from);
		(void)browser_view_text_context(view, told, sizeof(told), cursor, &purpose, &hints);
		(void)clock_gettime(CLOCK_MONOTONIC, &to);
		took = (double)(to.tv_sec - from.tv_sec) * 1000.0 + (double)(to.tv_nsec - from.tv_nsec) / 1000000.0;
		if (took < best)
			best = took;
	}
	*length = strlen(told);
	return best;
}

int
main(int argc, char **argv)
{
	struct browser_view *view;
	static char content[1 << 20];
	size_t cursor;
	size_t length;
	double took;
	int stack = 0;
	int i;

	if (argc < 2)
		return 2;
	if (browser_threads_set(shell_threads()) != 0)
		return 2;

	/* The run of the host around the caret. */
	expect(host(argv[1], "middle.html", "abcd", "place(h.firstChild,2);", &stack), "abcd", 2U, "the text around the caret");

	/* A commit comes into the text, and a deletion of its bytes takes it out again. */
	view = host(argv[1], "commit.html", "x", "place(h.firstChild,1);", &stack);
	(void)browser_view_commit_text(view, "こうえん", 0U, 0U);
	(void)browser_view_settle(view, 5.0, 0U);
	check(context_is(view, "xこうえん", 13U), "the committed text is told");
	(void)browser_view_commit_text(view, "", 12U, 0U);
	(void)browser_view_settle(view, 5.0, 0U);
	expect(view, "x", 1U, "a deletion of its bytes takes it out");

	/* Blocks, inline elements and line breaks. */
	expect(host(argv[1], "blocks.html", "<p>一</p><p id=\"p\">二三</p>", "place(p.firstChild,1);", &stack), "二三", 3U, "the caret's block alone");
	expect(host(argv[1], "inline.html", "a<b id=\"b\">b</b>c", "place(b.firstChild,1);", &stack), "abc", 2U, "inline elements are read through");
	expect(host(argv[1], "break.html", "a<br>b", "place(h.lastChild,1);", &stack), "b", 1U, "a line break ends the run");
	expect(host(argv[1], "element.html", "<span>ab</span><span>cd</span>", "place(h,1);", &stack), "abcd", 2U, "a caret between elements");
	expect(host(argv[1], "uneditable.html", "a<span contenteditable=\"false\">Z</span>bc", "place(h.lastChild,1);", &stack), "bc", 1U, "what is not edited ends the run");

	/* A selection is told nothing, a picture before the caret leaves nothing before it. */
	expect(host(argv[1], "selection.html", "abcd", "h.focus();getSelection().setBaseAndExtent(h.firstChild,1,h.firstChild,3);", &stack), "", 0U, "a selection is told nothing");
	expect(host(argv[1], "image.html", "a<img width=\"4\" height=\"4\">b", "place(h.lastChild,0);", &stack), "b", 0U, "nothing before a caret after a picture");

	/* The composed text is not told; the committed one is. */
	view = host(argv[1], "compose.html", "xy", "place(h.firstChild,1);", &stack);
	(void)browser_view_compose(view, "にほん", 9, 9);
	(void)browser_view_settle(view, 5.0, 0U);
	check(context_is(view, "xy", 1U), "the composed text is not told");
	(void)browser_view_commit_text(view, "日本", 0U, 0U);
	(void)browser_view_settle(view, 5.0, 0U);
	expect(view, "x日本y", 7U, "the commit of the composition is told");

	/* A no-break space is a space, a space typed at the end among them. */
	expect(host(argv[1], "nbsp.html", "a&nbsp;b", "place(h.firstChild,3);", &stack), "a b", 3U, "a no-break space is a space");
	view = host(argv[1], "space.html", "x", "place(h.firstChild,1);", &stack);
	(void)browser_view_commit_text(view, "a ", 0U, 0U);
	(void)browser_view_settle(view, 5.0, 0U);
	check(context_is(view, "xa ", 3U), "a space at the end is told as one byte");
	(void)browser_view_commit_text(view, "", 2U, 0U);
	(void)browser_view_settle(view, 5.0, 0U);
	expect(view, "x", 1U, "the deletion's bytes match the text told");

	/* A host of a frame of the same origin. */
	view = page(argv[1], "frame.html",
		    HEAD "<iframe id=\"k\" srcdoc=\"<div id=h contenteditable>ab</div>\"></iframe>"
		    "<script>var k=document.getElementById('k');k.onload=function(){var d=k.contentDocument,h=d.getElementById('h');"
		    "h.focus();d.getSelection().collapse(h.firstChild,1);};</script>",
		    BROWSER_THREADING_CALLER, &stack);
	(void)browser_view_settle(view, 5.0, 0U);
	expect(view, "ab", 1U, "a host in a frame");

	/* A view of its own threads tells no text until the commit is in the page. */
	view = page(argv[1], "own.html",
		    HEAD "<div id=\"h\" contenteditable>ab</div><script>var h=document.getElementById('h');h.focus();getSelection().collapse(h.firstChild,2);</script>",
		    BROWSER_THREADING_OWN, &stack);
	for (i = 0; i < 500 && !context_is(view, "ab", 2U); i++) {
		usleep(10000);
		browser_view_process(view);
	}
	check(context_is(view, "ab", 2U), "a view of its own threads tells the host's text");
	{
		char told[64];
		size_t at;
		int purpose;
		unsigned hints;

		(void)browser_view_commit_text(view, "c", 0U, 0U);
		check(!browser_view_text_context(view, told, sizeof(told), &at, &purpose, &hints), "no text while the commit is not in the page");
	}
	for (i = 0; i < 500 && !context_is(view, "abc", 3U); i++) {
		usleep(10000);
		browser_view_process(view);
	}
	expect(view, "abc", 3U, "then the new text");

	/* Bounds: a long paragraph, many paragraphs and many elements. */
	memset(content, 'a', 100000);
	content[100000] = '\0';
	view = host(argv[1], "long.html", content, "place(h.firstChild,50000);", &stack);
	took = context_time(view, &cursor, &length);
	printf("  long paragraph: %.3f ms\n", took);
	check(cursor == 2048U && length == 3072U && took < 50.0, "a long paragraph is cut around the caret");
	browser_view_destroy(view);

	for (i = 0; i < 10000; i++)
		memcpy(content + i * 8, "<p>a</p>", 8);
	content[80000] = '\0';
	view = host(argv[1], "paragraphs.html", content, "place(h.childNodes[5000].firstChild,1);", &stack);
	took = context_time(view, &cursor, &length);
	printf("  many paragraphs: %.3f ms\n", took);
	check(cursor == 1U && length == 1U && took < 50.0, "one of many paragraphs");
	browser_view_destroy(view);

	for (i = 0; i < 10000; i++)
		memcpy(content + i * 14, "<span>a</span>", 14);
	content[140000] = '\0';
	view = host(argv[1], "spans.html", content, "place(h.childNodes[5000].firstChild,1);", &stack);
	took = context_time(view, &cursor, &length);
	printf("  many elements: %.3f ms, %zu of %zu\n", took, cursor, length);
	check(cursor > 0U && cursor <= 512U && length <= 1024U && took < 50.0, "many elements are bounded");
	browser_view_destroy(view);

	/* The fields answer as before. */
	expect(page(argv[1], "area.html", HEAD "<textarea id=\"t\">こうえん</textarea><script>var t=document.getElementById('t');t.focus();t.setSelectionRange(3,3);</script>",
		    BROWSER_THREADING_CALLER, &stack), "こうえん", 9U, "a textarea");
	expect(page(argv[1], "input.html", HEAD "<input id=\"t\" value=\"abc\"><script>var t=document.getElementById('t');t.focus();t.setSelectionRange(1,1);</script>",
		    BROWSER_THREADING_CALLER, &stack), "abc", 1U, "an input");
	expect(page(argv[1], "password.html", HEAD "<input id=\"t\" type=\"password\" value=\"abc\"><script>document.getElementById('t').focus();</script>",
		    BROWSER_THREADING_CALLER, &stack), "", 0U, "a password field tells no text");

	printf("browser-editing-ime-context-host-test: %s (%d of %d failed)\n",
	       test_failed == 0 ? "PASS" : "FAIL", test_failed, test_passed + test_failed);
	return test_failed == 0 ? 0 : 1;
}

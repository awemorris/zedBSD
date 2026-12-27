/*
 * Host test: verifies that a failed page_layout() does not consume queued
 * web font changes or advance laid_out_fonts_whole, and that a subsequent
 * retry layout consumes them, reuses unaffected boxes, and passes
 * BROWSER_LAYOUT_CACHE=verify with zero mismatches.
 */

#include "page/page.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail_next_build = 0;

int __real_layout_build_reusing(struct layout_tree *tree, struct layout_tree *previous, int cached, struct css_engine *css, struct text_system *text, struct dom_document *document, layout_image_lookup image_lookup, layout_url_lookup url_lookup, void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition, size_t slack);
int __wrap_layout_build_reusing(struct layout_tree *tree, struct layout_tree *previous, int cached, struct css_engine *css, struct text_system *text, struct dom_document *document, layout_image_lookup image_lookup, layout_url_lookup url_lookup, void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition, size_t slack);

int
__wrap_layout_build_reusing(
	struct layout_tree *tree,
	struct layout_tree *previous,
	int cached,
	struct css_engine *css,
	struct text_system *text,
	struct dom_document *document,
	layout_image_lookup image_lookup,
	layout_url_lookup url_lookup,
	void *image_context,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	size_t slack)
{
	if (fail_next_build) {
		fail_next_build = 0;
		memset(tree, 0, sizeof(*tree));
		return ENOMEM;
	}
	return __real_layout_build_reusing(tree, previous, cached, css, text, document, image_lookup, url_lookup, image_context, width, height, scroll_x, scroll_y, transition, slack);
}

int
main(
	int argc,
	char **argv)
{
	struct page *page;
	struct text_font_paths paths;
	struct wb_buffer html;
	uint32_t old_laid_out_fonts;
	uint32_t old_laid_out_whole;
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <font.ttf>\n", argv[0]);
		return 1;
	}

	/* Forces layout cache verify mode so the retry is checked against a whole rebuild. */
	setenv("BROWSER_LAYOUT_CACHE", "verify", 1);

	/* Builds an HTML page whose @font-face points to the local font file via file://. */
	wb_buffer_init(&html);
	error = wb_buffer_printf(&html,
	    "<!doctype html><html><head><style>"
	    "@font-face { font-family: 'RetryF'; src: url('file://%s'); unicode-range: U+0400-04FF; }"
	    "body { font-family: 'RetryF', sans-serif; margin: 0; }"
	    "</style></head><body>"
	    "<div><p>Plain ASCII one</p></div>"
	    "<div><p>Plain ASCII two</p></div>"
	    "<div><p>\xd0\x9a\xd0\xb8\xd1\x80\xd0\xb8\xd0\xbb\xd0\xbb\xd0\xb8\xd1\x86\xd0\xb0</p></div>"
	    "</body></html>",
	    argv[1]);
	if (error != 0) {
		fprintf(stderr, "FAIL: html build %d\n", error);
		wb_buffer_release(&html);
		return 1;
	}

	page = NULL;
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error != 0) {
		fprintf(stderr, "FAIL: page_create %d\n", error);
		wb_buffer_release(&html);
		return 1;
	}
	memset(&paths, 0, sizeof(paths));
	paths.sans = argv[1];
	paths.mono = argv[1];
	paths.fallback = argv[1];
	error = page_open_fonts(page, &paths);
	if (error != 0) {
		fprintf(stderr, "FAIL: page_open_fonts %d\n", error);
		page_destroy(page);
		wb_buffer_release(&html);
		return 1;
	}
	error = page_load_html(page, html.data, html.length);
	wb_buffer_release(&html);
	if (error != 0) {
		fprintf(stderr, "FAIL: page_load_html %d\n", error);
		page_destroy(page);
		return 1;
	}

	/* Initial layout establishes a reusable tree and marks the Cyrillic subset wanted. */
	error = page_layout(page, 320, 240);
	if (error != 0 || !page->laid_out || !page->reuse_valid) {
		fprintf(stderr, "FAIL: initial layout error=%d laid_out=%d reuse=%d\n",
		    error, page->laid_out, page->reuse_valid);
		page_destroy(page);
		return 1;
	}

	/* Synchronously loads the wanted subset, queueing it in fonts_changed. */
	page_fonts_fetch_wanted(page);
	if (page->fonts_changed.count == 0 || page->fonts_whole_generation != page->reuse_fonts_whole) {
		fprintf(stderr, "FAIL: expected queued subset change (count=%zu whole=%u reuse=%u)\n",
		    page->fonts_changed.count, page->fonts_whole_generation, page->reuse_fonts_whole);
		page_destroy(page);
		return 1;
	}

	/* Forces a layout failure inside layout_build_reusing after page_fonts_mark_changed and page_fonts_install. */
	old_laid_out_fonts = page->laid_out_fonts;
	old_laid_out_whole = page->laid_out_fonts_whole;
	fail_next_build = 1;
	error = page_layout(page, 320, 240);
	if (error != ENOMEM) {
		fprintf(stderr, "FAIL: expected forced ENOMEM layout failure, got %d\n", error);
		page_destroy(page);
		return 1;
	}
	if (page->fonts_changed.count == 0 ||
	    page->laid_out_fonts != old_laid_out_fonts ||
	    page->laid_out_fonts_whole != old_laid_out_whole) {
		fprintf(stderr, "FAIL: failure mutated font state (count=%zu fonts=%u/%u whole=%u/%u)\n",
		    page->fonts_changed.count, page->laid_out_fonts, old_laid_out_fonts,
		    page->laid_out_fonts_whole, old_laid_out_whole);
		page_destroy(page);
		return 1;
	}

	/* Retries layout: must succeed, consume fonts_changed, and reuse unaffected boxes with 0 verify mismatches. */
	error = page_layout(page, 320, 240);
	if (error != 0 || page->fonts_changed.count != 0 ||
	    page->laid_out_fonts != page->fonts_generation ||
	    page->laid_out_fonts_whole != page->fonts_whole_generation ||
	    page->cache.mismatches != 0) {
		fprintf(stderr, "FAIL: retry error=%d count=%zu fonts=%u/%u whole=%u/%u mismatches=%lu\n",
		    error, page->fonts_changed.count, page->laid_out_fonts, page->fonts_generation,
		    page->laid_out_fonts_whole, page->fonts_whole_generation, (unsigned long)page->cache.mismatches);
		page_destroy(page);
		return 1;
	}

	page_destroy(page);
	printf("browser-font-retry-host-test: PASS\n");
	return 0;
}

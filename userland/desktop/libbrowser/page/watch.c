/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the lines of the times of a page's loading (base/watch.h) tell of the
 * page's elements: where the elements the environment names stand, the place
 * of a link to click, and how the videos go.  Called on the page's script
 * thread.  Nothing of the page is changed, and no layout is run for a look:
 * the places are told only while the page is laid out as it stands.
 *
 * The environment names, each a list of words separated by spaces:
 *
 *   BROWSER_WATCH_OUT    ids of elements whose inside is left out of the changes that count; the first is the player's
 *   BROWSER_WATCH_LINK   a part of the href of the link to click
 *   BROWSER_WATCH_AVOID  parts of the names of elements whose links are passed over
 *   BROWSER_WATCH_AD     parts of the class of an element around a video while it shows an advertisement
 */

#include "page/page.h"
#include "page/media-private.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest list of words of a variable, with its NUL (a longer one is cut). */
#define WATCH_WORDS_MAX		256U

/* The most links a look asks the places of. */
#define WATCH_LINKS_MAX		64U

/* The least size of the link to click, in CSS pixels (a thumbnail, not a line of text). */
#define WATCH_LINK_WIDTH	120.0
#define WATCH_LINK_HEIGHT	60.0

static void watch_words(const char *variable, char *words);
static int watch_word_in(const char *words, const char *text);
static int watch_attribute_has(const struct dom_element *element, const char *name, const char *words);
static int watch_avoided(const struct dom_node *node, const char *words);
static struct dom_node *watch_next(struct dom_node *node, const struct dom_node *root);
static int watch_out(struct page *page, struct page_watch *seen);
static void watch_media(struct page *page, struct page_watch *seen);

/*
 * Looks at the elements the environment names and at the page's videos.
 * The pictures and the places are told only when both are known (seen's
 * known); the videos always are.
 */
void
page_watch_look(
	struct page *page,
	struct page_watch *seen)
{
	int needs;
	int known;

	/* Nothing is seen until found. */
	memset(seen, 0, sizeof(*seen));
	seen->zoom = page->device_scale > 0.0 ? page->device_scale : 1.0;

	/* Without a document there is nothing. */
	if (page->document == NULL)
		return;

	/* The videos, which need no layout. */
	watch_media(page, seen);

	/* A page to be laid out (again) has no places that hold: asking for them would lay it out now. */
	needs = page_needs_layout_boxes(page);
	if (needs)
		return;

	/* The pictures and the elements left out. */
	known = page_images_look(page, seen);
	if (known)
		known = watch_out(page, seen);
	seen->known = known;
}

/*
 * Finds the link to click: the first in the document whose href has the part
 * the environment names, that is as large as a thumbnail, is wholly in the
 * viewport and is not in an element to pass over.  Reports 1 with its place
 * in CSS pixels of the viewport (x, y, width, height), or 0 (also when the
 * page is to be laid out again).
 */
int
page_watch_link(
	struct page *page,
	double rect[4])
{
	char wanted[WATCH_WORDS_MAX];
	char avoided[WATCH_WORDS_MAX];
	struct bind_intersection items[WATCH_LINKS_MAX];
	struct bind_margins margins;
	struct dom_element *element;
	struct dom_node *node;
	double root[4];
	size_t count;
	size_t index;
	int given;
	int error;
	int fits;
	int matches;
	int avoids;
	int needs;

	/* The words; without a part of an href there is no link to find. */
	watch_words("BROWSER_WATCH_LINK", wanted);
	watch_words("BROWSER_WATCH_AVOID", avoided);
	if (wanted[0] == '\0' || page->document == NULL)
		return 0;

	/* The places of a page to be laid out again do not hold. */
	needs = page_needs_layout_boxes(page);
	if (needs)
		return 0;

	/* The links of the document whose href has it, in its order, the places of a batch asked at once. */
	memset(&margins, 0, sizeof(margins));
	memset(items, 0, sizeof(items));
	count = 0;
	node = &page->document->node;
	while (node != NULL) {
		matches = 0;
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_A)
				matches = watch_attribute_has(element, "href", wanted);
		}
		if (matches) {
			avoids = watch_avoided(node, avoided);
			if (avoids)
				matches = 0;
		}
		if (matches) {
			items[count].target = node;
			count++;
		}
		node = watch_next(node, &page->document->node);

		/* Goes on until the batch is full or the document ends. */
		if (count < WATCH_LINKS_MAX && node != NULL)
			continue;

		/* The first of the batch that is large enough and wholly shown. */
		given = 0;
		error = 0;
		if (count != 0U)
			error = page_intersections(page, page->document, NULL, &margins, &margins, root, &given, items, count);
		if (error != 0)
			return 0;
		for (index = 0; index < count; index++) {
			fits = items[index].found && items[index].intersects;
			if (items[index].rect[2] < WATCH_LINK_WIDTH || items[index].rect[3] < WATCH_LINK_HEIGHT)
				fits = 0;
			if (items[index].rect[2] + 1.0 < items[index].target_rect[2] || items[index].rect[3] + 1.0 < items[index].target_rect[3])
				fits = 0;
			if (fits) {
				memcpy(rect, items[index].target_rect, 4U * sizeof(double));
				return 1;
			}
		}
		count = 0;
	}

	/* None is shown now. */
	return 0;
}

/* Reads a variable's list of words into words (WATCH_WORDS_MAX bytes; empty when it is not set). */
static void
watch_words(
	const char *variable,
	char *words)
{
	const char *value;

	/* The value, cut to the room. */
	words[0] = '\0';
	value = getenv(variable);
	if (value != NULL)
		(void)snprintf(words, WATCH_WORDS_MAX, "%s", value);
}

/* Tells whether one of the words of a list is a part of a text. */
static int
watch_word_in(
	const char *words,
	const char *text)
{
	char word[WATCH_WORDS_MAX];
	const char *part;
	size_t length;

	/* Each word in turn. */
	while (*words != '\0') {
		words += strspn(words, " ");
		length = strcspn(words, " ");
		if (length == 0U)
			break;
		memcpy(word, words, length);
		word[length] = '\0';
		part = strstr(text, word);
		if (part != NULL)
			return 1;
		words += length;
	}

	/* None is. */
	return 0;
}

/* Tells whether an attribute of an element has one of the words in its value. */
static int
watch_attribute_has(
	const struct dom_element *element,
	const char *name,
	const char *words)
{
	struct vm_string *value;
	struct wb_buffer text;
	int error;
	int has;

	/* An element without the attribute has none. */
	value = dom_attribute_ascii(element, name);
	if (value == NULL)
		return 0;

	/* The value as text. */
	wb_buffer_init(&text);
	has = 0;
	error = vm_string_to_utf8(value, &text);
	if (error == 0)
		has = watch_word_in(words, wb_buffer_string(&text));
	wb_buffer_release(&text);
	return has;
}

/* Tells whether a node is in an element whose name has one of the words. */
static int
watch_avoided(
	const struct dom_node *node,
	const char *words)
{
	const struct dom_element *element;
	struct wb_buffer text;
	int avoided;
	int error;

	/* Nothing to pass over. */
	if (words[0] == '\0')
		return 0;

	/* Each element around it. */
	avoided = 0;
	wb_buffer_init(&text);
	for (; node != NULL && !avoided; node = node->parent) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)node;
		wb_buffer_clear(&text);
		error = vm_string_to_utf8(element->local_name, &text);
		if (error == 0)
			avoided = watch_word_in(words, wb_buffer_string(&text));
	}
	wb_buffer_release(&text);
	return avoided;
}

/* Finds the node after a node in the document's order, or NULL after the last under root. */
static struct dom_node *
watch_next(
	struct dom_node *node,
	const struct dom_node *root)
{
	/* The first child, or the next of the nearest around it that has one. */
	if (node->first_child != NULL)
		return node->first_child;
	while (node != root && node != NULL) {
		if (node->next != NULL)
			return node->next;
		node = node->parent;
	}

	/* The document ended. */
	return NULL;
}

/* Finds where the elements left out stand (one not in the document, or without a box, has none): 1, or 0 when the layout does not tell. */
static int
watch_out(
	struct page *page,
	struct page_watch *seen)
{
	char words[WATCH_WORDS_MAX];
	char *word;
	struct bind_intersection item;
	struct bind_margins margins;
	struct dom_element *element;
	double root[4];
	size_t length;
	int given;
	int error;

	/* Each id of the list. */
	watch_words("BROWSER_WATCH_OUT", words);
	memset(&margins, 0, sizeof(margins));
	word = words;
	while (*word != '\0' && seen->out_count < PAGE_WATCH_OUT_MAX) {
		word += strspn(word, " ");
		length = strcspn(word, " ");
		if (length == 0U)
			break;
		if (word[length] != '\0') {
			word[length] = '\0';
			length++;
		}

		/* Its element, and the part of it that shows. */
		element = NULL;
		(void)dom_document_first_id(page->document, word, &element);
		word += length;
		if (element == NULL)
			continue;
		memset(&item, 0, sizeof(item));
		item.target = &element->node;
		given = 0;
		error = page_intersections(page, page->document, NULL, &margins, &margins, root, &given, &item, 1U);
		if (error != 0)
			return 0;
		if (!item.found || !item.intersects)
			continue;
		memcpy(seen->out[seen->out_count], item.target_rect, sizeof(seen->out[0]));
		seen->out_count++;
	}

	/* Succeeded: the places of those that have one. */
	return 1;
}

/* Reads how the page's videos with an engine go. */
static void
watch_media(
	struct page *page,
	struct page_watch *seen)
{
	char advertisement[WATCH_WORDS_MAX];
	char out[WATCH_WORDS_MAX];
	const struct page_media *media;
	const struct dom_node *node;
	const struct dom_element *element;
	struct dom_element *player;
	struct page_watch_media *told;
	char *word;
	size_t index;
	int advertises;

	/* The player: the element of the first id of the list of those left out. */
	watch_words("BROWSER_WATCH_OUT", out);
	word = out + strspn(out, " ");
	word[strcspn(word, " ")] = '\0';
	player = NULL;
	if (word[0] != '\0')
		(void)dom_document_first_id(page->document, word, &player);

	/* Each video of the page that has something to play. */
	watch_words("BROWSER_WATCH_AD", advertisement);
	for (index = 0; index < page->media.count && seen->media_count < PAGE_WATCH_MEDIA_MAX; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->element == NULL || media->engine == NULL)
			continue;

		/* A sound is not told (a page keeps some ready that it may never play). */
		if (media->element->tag != DOM_TAG_VIDEO)
			continue;
		told = &seen->media[seen->media_count];
		seen->media_count++;
		told->number = (unsigned)index;
		told->layer = media->layer_id;
		told->time = media->current_time;
		told->ready = media->ready_state;
		told->paused = media->paused;
		told->width = media->bitmap.width;
		told->height = media->bitmap.height;

		/* What is around it: the player, and the sign of an advertisement. */
		for (node = &media->element->node; node != NULL; node = node->parent) {
			if (node->type != DOM_ELEMENT)
				continue;
			element = (const struct dom_element *)node;
			if (element == player)
				told->player = 1;
			advertises = watch_attribute_has(element, "class", advertisement);
			if (advertises)
				told->advertisement = 1;
		}
	}
}

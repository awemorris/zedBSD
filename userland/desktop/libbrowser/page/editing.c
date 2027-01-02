/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Typing, deleting and an input method in an editing host (an element
 * contenteditable makes editable).  The host of the focused element takes
 * the keys and the input method's text, or the body of the focused document
 * when it is a host and nothing has the focus (an iframe's body editor).  A
 * form control keeps its own text (form.c).
 *
 * A key that types, Backspace, Delete and Enter change the DOM between
 * beforeinput (which can cancel it, with the range the edit reaches, none for
 * plain text), textInput for a text (a "\n" for Enter), and input; the
 * arrows, Home and End move the selection.  Enter splits the paragraph, and
 * breaks the line with Shift or in plain text.  The DOM's side of an edit is
 * the prelude's editing.js and editing-blocks.js, which also join the lines
 * a deletion reaches across.  A paste of plain text goes in the same way as
 * one edit (insertFromPaste), each of its line breaks splitting or breaking.
 *
 * The page hears of what is composed and committed: a keydown of keyCode
 * 229 ("Process") and its keyup around it, compositionstart (with the
 * selected text), compositionupdate, beforeinput, then the DOM takes the
 * text in place of what was composed before (of what was selected, the
 * first time) with the input method's cursor, and input.  The composed
 * text is in the DOM, on its grounds or underlined (neither when composed
 * bare); beforeinput of a composition cannot be canceled.  A commit also
 * offers textInput before the DOM, and ends in compositionend; no text ends
 * the composing and takes the text out.  A press inside the host composed in
 * ends the composition.  The composition
 * ends once, with the text last told, which stays in the DOM, when the focus
 * leaves the host, the view loses the focus, the page is put away or the
 * host stops being editable; a host taken out of the document, or one in a
 * document no longer shown, hears nothing.  An input method's deletion
 * around the caret is an edit around what it composes.
 *
 * The document's selection (the prelude's selection.js) is where the input
 * method's caret is and what is painted: the pointer selects with it
 * (selecting.c), a range of text is highlighted, and a caret is drawn while
 * it is in the focused host.  Neither is drawn over what is not seen
 * (hidden, or with no opacity).
 */

#include "page/page.h"
#include "page/find.h"
#include "paint/paint.h"
#include "text/text.h"
#include "userland/desktop/artwork/compose.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * The most text nodes and pictures one paint highlights: in the page's layout, and in a
 * frame's, where each node is looked for in the whole tree.  In the page's,
 * the nodes with nothing to highlight (hidden, or kept from being selected)
 * are not counted, but no more than EDITING_LOOKED times as many are looked
 * at; in a frame's, no more are looked at than highlighted, the search of
 * each costing the whole tree.
 */
#define EDITING_TEXTS_MAX	4096
#define EDITING_FRAME_TEXTS_MAX	256
#define EDITING_LOOKED		4

/* The lines of a text node asked for at first, and at most (the room is doubled until they all fit). */
#define EDITING_LINES		64
#define EDITING_LINES_MAX	65536

/* An opacity that shows nothing (as the painting skips it). */
#define EDITING_OPACITY_NONE	0.002f

/* The most nodes, and clusters of their text, looked through for the character after a caret. */
#define EDITING_CARET_NODES	256
#define EDITING_CARET_CLUSTERS	256

/*
 * The most text an input method is told before and after the caret of a host, the most nodes stepped over to find it each
 * way, and the most elements asked for their display, both ways together.
 */
#define EDITING_CONTEXT_BEFORE		2048
#define EDITING_CONTEXT_AFTER		1024
#define EDITING_CONTEXT_NODES		512
#define EDITING_CONTEXT_STYLES		128

/* The units of a text, from from to to, that are told around the caret. */
struct editing_span {
	const struct dom_character_data *text;
	size_t from;
	size_t to;
};

/* What a walk from the caret of a host reads with: the host, room for a style, and how many more elements may be asked. */
struct editing_walk {
	struct page *page;
	const struct dom_element *host;
	struct css_style *style;
	unsigned styles;
};

/* The units of an empty text, told where a text of none has no units of its own. */
static const uint16_t editing_empty[1] = { 0 };

static int editing_takes(struct page *page, const struct dom_element *host);
static int editing_reachable(struct page *page, const struct dom_element *host);
static int editing_compose(struct page *page, struct dom_element *host, const struct wb_units *composed, size_t begin, size_t cursor);
static int editing_update(struct page *page, struct dom_element *host, const struct wb_units *composed, int first, size_t begin, size_t cursor);
static int editing_select(struct page *page, struct dom_element *host);
static int editing_offset(const char *text, int bytes, size_t length, size_t *units);
static int editing_remove(struct page *page, struct dom_element *host, uint32_t before, uint32_t after);
static int editing_input(struct page *page, struct dom_element *host, int edit, const uint16_t *data, size_t length, int composing);
static int editing_commit(struct page *page, struct dom_element *host, const struct wb_units *committed);
static int editing_told(struct page *page, struct dom_element *host, const struct wb_units *text);
static int editing_before(struct page *page, struct dom_element *host, int edit, const struct wb_units *text, int composing, struct vm_cell *range, int *canceled);
static int editing_insert(struct page *page, struct dom_element *host, const struct wb_units *text, int composing, int *stopped);
static int editing_offer(struct page *page, struct dom_element *host, const struct wb_units *text, int *canceled);
static int editing_change(struct page *page, struct dom_element *host, int edit, const struct wb_units *text, const struct wb_units *html, int composing);
static int editing_commit_text(struct page *page, struct dom_element *host, const struct wb_units *text, int composing);
static int editing_target(struct page *page, struct dom_element *host, int edit, struct vm_cell **range);
static int editing_type(struct page *page, struct dom_element *host, int edit, const struct wb_units *text, const struct wb_units *html);
static int editing_transfer(struct page *page, struct dom_element *host, const struct bind_clipboard_data *data);
static int editing_move_of(const char *key, int control);
static int editing_paste(struct page *page, struct dom_element *host, const struct bind_clipboard_data *data, int edit);
static int editing_dom_edit(int edit);
static int editing_pastes(int edit);
static void editing_reveal(struct page *page);
static int editing_context_place(struct page *page, struct dom_element *host, struct dom_node **node, size_t *before, size_t *after);
static size_t editing_context_spans(struct editing_walk *walk, const struct dom_node *node, size_t offset, int forward, size_t limit, struct editing_span *spans, size_t *total);
static const struct dom_node *editing_context_text(struct editing_walk *walk, const struct dom_node *container, const struct dom_node *candidate, int forward, unsigned *nodes);
static int editing_context_inline(struct editing_walk *walk, struct dom_element *element);
static int editing_context_ends(struct editing_walk *walk, struct dom_element *element);
static int editing_context_append(struct wb_units *units, const struct editing_span *span);
static const char *editing_input_type(int edit, int composing);
static const struct wb_units *editing_data(const struct dom_element *host, int edit, const struct wb_units *text);
static int editing_inside(const struct dom_node *host, const struct dom_node *node);
static int editing_selected(struct page *page, struct dom_element *host, struct wb_units *text);
static struct dom_node *editing_after(struct dom_node *node);
static struct dom_node *editing_next(struct dom_node *node);
static struct dom_node *editing_child(struct dom_node *node, uint32_t offset);
static void editing_finder(struct page *page, const struct layout_tree *tree, struct layout_finder *find);
static void editing_caret_block(struct page *page, struct layout_tree *tree, struct dom_element *host);
static int editing_caret_next(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_element *host, struct dom_node *node, uint32_t offset, const struct layout_rect *caret, struct dom_node **text, struct layout_rect *rect);
static int editing_same_line(const struct layout_rect *caret, const struct layout_rect *glyph);
static void editing_clamp(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_element *host, struct layout_rect *rect);
static int editing_paint_caret(struct page *page, struct paint_list *list, const struct layout_tree *tree, struct dom_node *node, uint32_t offset, uint32_t ink);
static int editing_paint_selection(struct page *page, struct paint_list *list, const struct layout_tree *tree, const struct dom_document *document, struct dom_node *start, uint32_t start_offset, struct dom_node *end, uint32_t end_offset, int *under);
static int editing_mark_order(const void *first, const void *second);
static int editing_paint_range(struct page *page, struct paint_list *list, const struct layout_tree *tree, struct dom_node *start, uint32_t start_offset, struct dom_node *end, uint32_t end_offset, int underline, const struct wb_vector *covered);
static int editing_paint_uncovered(struct page *page, struct paint_list *list, const struct layout_tree *tree, struct dom_node *node, size_t from, size_t to, int underline, const struct wb_vector *covered, int *drawn);
static int editing_selection_styled(const struct layout_tree *tree, const struct dom_node *node);
static int editing_paint_text(struct page *page, struct paint_list *list, const struct layout_tree *tree, struct dom_node *node, size_t from, size_t to, int underline, int *drawn);
static int editing_is_picture(const struct dom_node *node);
static int editing_paint_picture(struct page *page, struct paint_list *list, const struct layout_tree *tree, struct dom_node *node, int *drawn);
static const struct layout_box *editing_box_lookup(void *context, const struct dom_node *node);
static const struct layout_box *editing_page_lookup(void *context, const struct dom_node *node);

/*
 * Tells a host's page that an undo or a redo is about to change it
 * (beforeinput); *canceled says that a listener refused it.
 */
int
page_editing_history_before(
	struct page *page,
	struct dom_element *host,
	const char *input_type,
	int *canceled)
{
	struct bind_input input;
	struct bind_window *window;
	int skipped;
	int error;

	/* Nobody to hear it is nobody to refuse it. */
	*canceled = 0;
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "beforeinput");
	if (skipped)
		return 0;

	/* The event, which carries no data and no range. */
	memset(&input, 0, sizeof(input));
	input.type = "beforeinput";
	input.input_type = input_type;
	input.cancelable = 1;
	error = bind_fire_input_event(window, &host->node, &input, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the change to come. */
	return 0;
}

/* Tells a host's page of an undo or a redo made (input), and shows the caret it put back. */
int
page_editing_history_input(
	struct page *page,
	struct dom_element *host,
	const char *input_type)
{
	struct bind_input input;
	struct bind_window *window;
	int canceled;
	int skipped;
	int error;

	/* The event, or the jobs the change left when nobody hears it. */
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "input");
	if (skipped) {
		error = bind_checkpoint(window);
		if (error != 0)
			return error;
	} else {
		memset(&input, 0, sizeof(input));
		input.type = "input";
		input.input_type = input_type;
		error = bind_fire_input_event(window, &host->node, &input, &canceled);
		if (error != 0)
			return error;
	}
	editing_reveal(page);

	/* Succeeded: the page heard of the change. */
	return 0;
}

/*
 * Finds the editing host that takes an input method's text: the host of the
 * focused element (itself when it is one), or the body of the focused
 * document when nothing has the focus and it is a host; NULL for none.
 */
struct dom_element *
page_editing_host(
	struct page *page)
{
	struct dom_element *element;
	struct dom_document *document;
	int kind;
	int host;

	/* The host of the focused element: a form control keeps its own text, and an element not edited has none. */
	element = page_focused_element(page);
	if (element != NULL) {
		kind = dom_control_kind(element);
		if (kind != DOM_CONTROL_NONE)
			return NULL;
		return dom_editing_host_of(element);
	}

	/* Without one, the body of the document that has the focus. */
	document = page_focused_document(page);
	element = page_document_body(document);
	if (element == NULL)
		return NULL;

	/* Only an editing host takes it. */
	host = dom_element_editing_host(element);
	if (!host)
		return NULL;

	/* The host. */
	return element;
}

/*
 * Gives the text an input method reads around the caret of a host: the run of
 * its block the caret is in, through inline elements, up to a line break, a
 * picture, a field or what is not edited.  text takes it as UTF-8, a no-break
 * space as a space, and *caret the byte offset of the caret in it; the text
 * the input method composes is left out.  Nothing (no text and offset 0) is
 * told while something is selected, or for a want of memory.
 */
void
page_editing_context(
	struct page *page,
	struct dom_element *host,
	struct wb_buffer *text,
	size_t *caret)
{
	static const size_t limits[2] = { EDITING_CONTEXT_BEFORE, EDITING_CONTEXT_AFTER };
	struct editing_span *spans[2];
	struct editing_walk walk;
	struct wb_units units;
	struct dom_node *node;
	size_t counts[2];
	size_t totals[2];
	size_t offsets[2];
	size_t index;
	size_t split;
	size_t start;
	int found;
	int error;
	int side;

	/* Where the caret is, and where the composed text stands around it. */
	*caret = 0;
	start = text->length;
	found = editing_context_place(page, host, &node, &offsets[0], &offsets[1]);
	if (!found)
		return;

	/* The texts before and after it, and room for the style an element is asked for. */
	walk.page = page;
	walk.host = host;
	walk.styles = EDITING_CONTEXT_STYLES;
	walk.style = malloc(sizeof(*walk.style));
	spans[0] = malloc(EDITING_CONTEXT_NODES * 2U * sizeof(**spans));
	spans[1] = NULL;
	if (walk.style == NULL || spans[0] == NULL) {
		free(walk.style);
		free(spans[0]);
		return;
	}

	/* Both sides, each going away from the caret. */
	spans[1] = spans[0] + EDITING_CONTEXT_NODES;
	for (side = 0; side < 2; side++)
		counts[side] = editing_context_spans(&walk, node, offsets[side], side, limits[side], spans[side], &totals[side]);

	/* Put in the order of the page: the ones before the caret were found going back. */
	wb_units_init(&units);
	error = 0;
	for (index = counts[0]; index > 0 && error == 0; index--)
		error = editing_context_append(&units, &spans[0][index - 1U]);

	/* The caret stands after them. */
	split = units.length;
	for (index = 0; index < counts[1] && error == 0; index++)
		error = editing_context_append(&units, &spans[1][index]);

	/* The spans and the style are done with. */
	free(spans[0]);
	free(walk.style);

	/* A no-break space is told as the space it was typed as. */
	for (index = 0; index < units.length; index++) {
		if (units.data[index] == 0x00a0U)
			units.data[index] = 0x20U;
	}

	/* As UTF-8, the caret after the part before it. */
	if (error == 0)
		error = wb_units_to_utf8(units.data, split, text);

	/* Then the part after it. */
	if (error == 0) {
		*caret = text->length - start;
		error = wb_units_to_utf8(units.data + split, units.length - split, text);
	}

	/* Nothing is told for a want of memory. */
	wb_units_release(&units);
	if (error != 0) {
		text->length = start;
		*caret = 0;
	}
}

/*
 * Puts the text an input method composes into the focused editing host (an
 * empty text ends the composition); begin and cursor are the byte offsets of
 * its cursor, begin -1 when it is a caret and cursor -1 at the text's end.
 * A cursor of KA_COMPOSE_BARE is at begin, in text composed bare.  Nothing
 * without a host.
 */
int
page_editing_compose(
	struct page *page,
	const char *text,
	int begin,
	int cursor)
{
	struct dom_element *host;
	struct wb_units composed;
	size_t from;
	size_t to;
	int differs;
	int same;
	int caret;
	int bare;
	int error;

	/* Only an editing host composes. */
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* Text composed bare has its cursor at begin. */
	bare = 0;
	if (begin >= 0 && cursor == KA_COMPOSE_BARE) {
		cursor = begin;
		bare = 1;
	}

	/* The text as UTF-16, on one line. */
	error = page_text_units(text, 0, &composed);
	if (error != 0) {
		wb_units_release(&composed);
		return error;
	}

	/* The cursor in units: at the end when it is hidden or past it, and the chosen part from its start to it. */
	error = editing_offset(text, cursor, composed.length, &to);
	from = to;
	if (error == 0 && begin >= 0)
		error = editing_offset(text, begin, composed.length, &from);
	if (error != 0) {
		wb_units_release(&composed);
		return error;
	}

	/* The input method's cursor shows unless it hides it or a part is chosen; that, and whether the text is bare, are only drawn. */
	caret = 0;
	if (cursor >= 0 &&
	    !(begin >= 0 && from < to))
		caret = 1;

	/* Only a change is drawn. */
	if (page->editing.caret != caret || page->editing.bare != bare) {
		page->editing.caret = caret;
		page->editing.bare = bare;
		page->focus_generation++;
	}

	/* Nothing composed and nothing to compose is no key at all, and neither is the text told already with its cursor where it is. */
	same = 0;
	if (page->editing.composing && composed.length == page->editing.composed.length) {
		differs = 0;
		if (composed.length != 0)
			differs = memcmp(composed.data, page->editing.composed.data, composed.length * sizeof(uint16_t));
		if (differs == 0 && from == page->editing.cursor_begin && to == page->editing.cursor)
			same = 1;
	}
	if (same || (composed.length == 0 && !page->editing.composing)) {
		wb_units_release(&composed);
		return 0;
	}

	/* The key, then the composition, while the host is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0) {
		wb_units_release(&composed);
		return error;
	}
	error = page_process_key(page, "keydown");
	if (error == 0)
		error = editing_compose(page, host, &composed, from, to);
	if (error == 0)
		error = page_process_key(page, "keyup");
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	wb_units_release(&composed);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/*
 * Deletes before and after bytes of UTF-8 around the caret of the focused
 * editing host for an input method, around what it composes: an edit the page
 * hears of, and can cancel unless the input method composes.  Nothing without
 * a host.
 */
int
page_editing_delete(
	struct page *page,
	uint32_t before,
	uint32_t after)
{
	struct dom_element *host;
	int error;

	/* Only an editing host takes it. */
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* The edit, while the host is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;
	error = editing_remove(page, host, before, after);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;

	/* Succeeded: the text is out, or the page kept it. */
	return 0;
}

/*
 * Commits an input method's text to the focused editing host: the page
 * hears of it, and of the end of a composition; nothing without a host.
 */
int
page_editing_commit(
	struct page *page,
	const char *text)
{
	struct dom_element *host;
	struct wb_units committed;
	int error;

	/* Only an editing host takes the text. */
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* The text as UTF-16, with its line breaks. */
	error = page_text_units(text, 1, &committed);
	if (error != 0) {
		wb_units_release(&committed);
		return error;
	}

	/* The key, then the text, while the host is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0) {
		wb_units_release(&committed);
		return error;
	}
	error = page_process_key(page, "keydown");
	if (error == 0)
		error = editing_commit(page, host, &committed);
	if (error == 0)
		error = page_process_key(page, "keyup");
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	wb_units_release(&committed);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/*
 * Does what a key does in the focused editing host: types its text in place
 * of what is selected, deletes (Backspace, Delete, a word with Control),
 * splits the paragraph (Enter) or breaks the line (Shift+Enter, or Enter in
 * plain text), or moves the caret or, with Shift, the selection's focus (the
 * arrows, Home, End, Page Up, Page Down; with Control the arrows to the sides
 * go by words, those up and down by paragraphs, and Home and End to the
 * host's ends).  With Control, B, I and U (letter, the Latin letter at the
 * key's place) format what is selected in rich text.  The other keys held with
 * Control, those held with Alt or Meta and the rest are not the host's.  A composition of the
 * input method ends before the key is carried out, so an Enter that reaches
 * the page during one keeps the composed text and then splits after it (an
 * input method that takes Enter to commit passes none on).  *handled says
 * whether the key was.
 */
int
page_editing_key(
	struct page *page,
	const char *key,
	int letter,
	const char *text,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *host;
	struct wb_units typed;
	int control;
	int shifted;
	int format;
	int typing;
	int enter;
	int plain;
	int edit;
	int move;
	int moved;
	int differs;
	int composing;
	int error;

	/* Only an editing host takes keys, and none held with Alt or Meta. */
	*handled = 0;
	host = page_editing_host(page);
	if (host == NULL || key == NULL)
		return 0;
	if ((modifiers & (BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* The formatting the key asks for, which Control and no Shift give the letters B, I and U. */
	control = (modifiers & BIND_MOD_CTRL) != 0U;
	shifted = (modifiers & BIND_MOD_SHIFT) != 0U;
	format = -1;
	if (control && !shifted && letter == 'b')
		format = BIND_EDIT_BOLD;
	if (control && !shifted && letter == 'i')
		format = BIND_EDIT_ITALIC;
	if (control && !shifted && letter == 'u')
		format = BIND_EDIT_UNDERLINE;

	/* A host of plain text has no formatting: the key is left alone, what is composed with it. */
	if (format >= 0) {
		plain = dom_element_editing_plain(host);
		if (plain)
			return 0;
	}

	/* The move of the selection a key makes; with Control a key does nothing else here but format or delete a word (not with Shift). */
	move = editing_move_of(key, control);
	if (control && move < 0 && format < 0) {
		differs = strcmp(key, "Backspace");
		if (differs != 0)
			differs = strcmp(key, "Delete");
		if (differs != 0 || (modifiers & BIND_MOD_SHIFT) != 0U)
			return 0;
	}

	/* A key that types: its text, which Enter, Tab and a control character are not. */
	typing = move < 0 && format < 0 && text != NULL && text[0] != '\0';
	if (typing && ((unsigned char)text[0] < 0x20U || (unsigned char)text[0] == 0x7fU))
		typing = 0;
	enter = 0;
	differs = strcmp(key, "Enter");
	if (differs == 0) {
		enter = 1;
		typing = 0;
	}
	differs = strcmp(key, "Tab");
	if (differs == 0)
		typing = 0;

	/* The edit the key makes, when it is not a move. */
	edit = -1;
	if (typing)
		edit = BIND_EDIT_INSERT;
	differs = strcmp(key, "Backspace");
	if (!typing && differs == 0)
		edit = BIND_EDIT_BACKWARD;
	differs = strcmp(key, "Delete");
	if (!typing && differs == 0)
		edit = BIND_EDIT_FORWARD;
	if (control && edit == BIND_EDIT_BACKWARD)
		edit = BIND_EDIT_WORD_BACKWARD;
	if (control && edit == BIND_EDIT_FORWARD)
		edit = BIND_EDIT_WORD_FORWARD;
	if (enter)
		edit = BIND_EDIT_PARAGRAPH;
	if (format >= 0)
		edit = format;
	if (edit < 0 && move < 0)
		return 0;

	/* What is composed ends first, as the key changes where its text stands; the input method drops it. */
	composing = page->editing.composing;
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* A listener of compositionend may have taken the host away, which ends the key. */
	host = page_editing_host(page);
	if (host == NULL) {
		*handled = composing;
		return 0;
	}

	/* Enter breaks the line, and does not split the paragraph, with Shift or in a host of plain text. */
	plain = dom_element_editing_plain(host);
	if (edit == BIND_EDIT_PARAGRAPH && ((modifiers & BIND_MOD_SHIFT) != 0U || plain))
		edit = BIND_EDIT_LINE_BREAK;

	/* The host is kept alive across the page's listeners. */
	wb_units_init(&typed);
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;

	/* A move of the selection, or an edit. */
	if (move >= 0) {
		error = bind_editing_move(page_input_window(page, &host->node), &host->node, move, (modifiers & BIND_MOD_SHIFT) != 0U, &moved);
		if (error == 0 && moved) {
			*handled = 1;
			editing_reveal(page);
		}
	} else {
		*handled = 1;
		if (typing)
			error = page_text_units(text, 0, &typed);
		else if (enter)
			error = page_text_units("\n", 1, &typed);
		if (error == 0)
			error = editing_type(page, host, edit, &typed, NULL);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	wb_units_release(&typed);
	if (error != 0)
		return error;

	/* Succeeded: the key is carried out, or is not the host's. */
	return 0;
}

/*
 * Ends the composition in an editing host, with the text it was last told
 * of; how says who ends it (PAGE_EDITING_*).  Nothing when none is
 * composed.
 */
int
page_editing_end(
	struct page *page,
	int how)
{
	struct dom_element *host;
	struct dom_element *now;
	struct wb_units text;
	uint32_t session;
	int reachable;
	int error;

	/* Told once. */
	if (!page->editing.composing)
		return 0;
	host = page->editing.host;
	page->editing.composing = 0;
	page->editing.host = NULL;

	/* A composition the page ends itself is one the input method must drop too. */
	if (how != PAGE_EDITING_OVER)
		page->document->compose_session++;

	/* A host that hears nothing (gone, or in a document no longer shown). */
	reachable = editing_reachable(page, host);
	if (reachable)
		bind_composition_clear(page_input_window(page, &host->node));
	if (how == PAGE_EDITING_DROP || !reachable) {
		wb_units_clear(&page->editing.composed);
		return 0;
	}

	/* The text, the caller's own as a listener may start another composition. */
	wb_units_init(&text);
	error = wb_units_append(&text, page->editing.composed.data, page->editing.composed.length);
	if (error != 0) {
		wb_units_release(&text);
		return error;
	}

	/* compositionend, while the host is kept alive across the page's listeners. */
	session = page->document->compose_session;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0) {
		wb_units_release(&text);
		return error;
	}
	error = bind_fire_composition_event(page_input_window(page, &host->node), &host->node, "compositionend", text.data, text.length);
	wb_units_release(&text);

	/*
	 * A listener of an input method's own end that moved the focus away and
	 * back to the host (a blur and a focus of it) leaves the session as it
	 * was: a new session would make the program start the input method
	 * again for the field it is in.
	 */
	now = NULL;
	if (error == 0 && how == PAGE_EDITING_OVER && !page->editing.composing)
		now = page_editing_host(page);
	if (now == host)
		page->document->compose_session = session;

	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the end. */
	return 0;
}

/*
 * Finds where an editing host's caret is, for an input method's candidates:
 * the start of the part it converts, else the selection's focus when it is
 * in the host, else the host's start, in the page's layout units (an iframe's
 * document placed on the page), as the last layout made has it, kept within a
 * host that scrolls or clips.
 * Returns 1 when an editing host takes text, with *placed when rect was
 * found, else 0.  Nothing is laid out.
 */
int
page_editing_caret(
	struct page *page,
	struct layout_rect *rect,
	int *placed)
{
	struct dom_element *host;
	struct layout_tree *tree;
	struct layout_finder find;
	struct dom_node *node;
	struct dom_node *start;
	struct dom_node *end;
	struct dom_node *focus;
	uint32_t start_offset;
	uint32_t end_offset;
	uint32_t offset;
	uint32_t chosen;
	layout_unit left;
	layout_unit top;
	int backward;
	int inside;
	int found;

	/* Only an editing host has one. */
	*placed = 0;
	memset(rect, 0, sizeof(*rect));
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* The layout of its document. */
	found = page_frame_tree(page, host->node.document, &tree, &left, &top);
	if (!found)
		return 1;
	editing_finder(page, tree, &find);

	/* The selection's focus in the host, or the place before the host's first content. */
	node = &host->node;
	offset = 0;
	found = bind_selection_points(page_input_window(page, &host->node), &start, &start_offset, &end, &end_offset, &backward);
	if (found) {
		focus = backward ? start : end;
		inside = editing_inside(&host->node, focus);
		if (inside) {
			node = focus;
			offset = backward ? start_offset : end_offset;
		}
	}

	/* While a part is converted, its start, which stays as its end moves from candidate to candidate. */
	if (page->editing.composing &&
	    page->editing.host == host &&
	    page->editing.cursor_begin < page->editing.cursor) {
		chosen = (uint32_t)(page->editing.cursor - page->editing.cursor_begin);
		if (node->type == DOM_TEXT && offset >= chosen)
			offset -= chosen;
	}

	/* Its rectangle there, or the host's start. */
	found = layout_caret_rect(tree, &find, node, offset, rect);
	if (!found && node != &host->node)
		found = layout_caret_rect(tree, &find, &host->node, 0, rect);
	if (!found)
		return 1;
	editing_clamp(tree, &find, host, rect);

	/* On the page. */
	rect->x += left;
	rect->y += top;
	*placed = 1;

	/* Succeeded: an editing host, with its caret. */
	return 1;
}

/*
 * Ends the composition of an input method when the press at a point of the
 * page is inside the host composed in (before the caret moves there).
 */
int
page_editing_press_ends(
	struct page *page,
	int x,
	int y)
{
	struct dom_node *hit;
	int offset_x;
	int offset_y;
	int inside;
	int error;

	/* Only while something is composed. */
	if (!page->editing.composing)
		return 0;

	/* A press inside the host composed in ends it. */
	hit = page_hit_node(page, x, y, &offset_x, &offset_y);
	inside = 0;
	if (hit != NULL)
		inside = editing_inside(&page->editing.host->node, hit);
	if (!inside)
		return 0;
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* Succeeded: the composition ended. */
	return 0;
}

/* Gives the editing host a node is edited in: its own element's, or its parent's for text (NULL for none). */
struct dom_element *
page_editing_host_of_node(
	const struct dom_node *node)
{
	const struct dom_element *element;
	struct dom_element *host;

	/* The element of the node. */
	element = NULL;
	if (node->type == DOM_ELEMENT)
		element = (const struct dom_element *)node;
	else if (node->parent != NULL && node->parent->type == DOM_ELEMENT)
		element = (const struct dom_element *)node->parent;
	if (element == NULL)
		return NULL;

	/* Its host. */
	host = dom_editing_host_of(element);

	/* The host, or none. */
	return host;
}

/*
 * Puts in a tree of a document the marks of the text an input method composes
 * in its editing host: over each of its lines the grounds and ink that suit
 * the text's colour, then those of the chosen part over that part.  None
 * while the view has not its program's focus, or when the text is not in one
 * text node, its colour does not show, or it takes more marks than a tree
 * keeps; the composed text is then underlined (page_paint_editing).  None
 * of text composed bare, which is not underlined either.
 */
void
page_compose_marks(
	struct page *page,
	struct layout_tree *tree,
	const struct dom_document *document)
{
	struct layout_rect rects[LAYOUT_MARKS + 1];
	const struct ka_compose_colors *colors;
	const struct layout_box *box;
	struct layout_finder find;
	struct layout_mark *mark;
	struct bind_window *window;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	layout_unit reach;
	layout_unit middle;
	uint32_t color;
	size_t chosen_from;
	size_t chosen_to;
	size_t whole;
	size_t count;
	size_t index;
	int found;
	int seen;
	int light;

	/* Nothing marked until the composed text is found, and nothing of text composed bare. */
	tree->mark_count = 0;
	tree->composition_marked = 0;
	if (!page->window_focused ||
	    !page->editing.composing ||
	    page->editing.bare)
		return;

	/* The composed text of the document's window, in one text node. */
	window = page->window;
	if (document != page->document) {
		if (document == NULL)
			return;

		/* A frame's window. */
		window = document->view;
	}

	/* Its node and the offsets around it. */
	found = bind_composition_points(window, &start, &start_offset, &end, &end_offset);
	if (!found ||
	    start != end ||
	    start->type != DOM_TEXT ||
	    start_offset >= end_offset)
		return;

	/* Its box, whose colour has to show. */
	editing_finder(page, tree, &find);
	box = find.lookup(find.context, start);
	if (box == NULL)
		return;

	/* The color its text is drawn in. */
	color = box->style->color;

	/* The fill color takes its place where one is set. */
	if (box->style->text_fill_set)
		color = box->style->text_fill_color;

	/* Text that does not show gets no ground, which would show it. */
	seen = page_box_seen(box);
	if ((color >> 24) == 0U || !seen)
		return;

	/* The set that suits the color. */
	light = ka_compose_light(color);
	colors = ka_compose_colors_of(light);

	/* Where the whole of it lies, one rectangle a line. */
	count = layout_text_rects(tree, &find, start, start_offset, end_offset, rects, LAYOUT_MARKS + 1U);
	whole = count;

	/* And the chosen part, within the composed text. */
	chosen_from = start_offset + page->editing.cursor_begin;
	chosen_to = start_offset + page->editing.cursor;

	/* A part that runs past the composed text ends with it. */
	if (chosen_to > end_offset)
		chosen_to = end_offset;

	/* Its rectangles go after the whole's. */
	if (chosen_from < chosen_to)
		count += layout_text_rects(tree, &find, start, chosen_from, chosen_to, rects + count, LAYOUT_MARKS + 1U - count);

	/* Nothing laid out, or more lines than the tree keeps marks for: the underline is drawn. */
	if (whole == 0 || count > LAYOUT_MARKS)
		return;

	/* A line's ground starts no higher than the glyphs of the line above reach, which it would hide. */
	for (index = 0; index < count; index++) {
		found = layout_line_above_reach(tree, &find, start, &rects[index], &reach);
		if (!found)
			continue;

		/* Nor lower than its middle, so that its baseline stays within it. */
		middle = rects[index].y + rects[index].height / 2;
		if (reach > middle)
			reach = middle;

		/* Its ground starts where the glyphs above end, when they reach into it. */
		if (reach <= rects[index].y)
			continue;

		/* The rest of the rectangle, below them. */
		rects[index].height -= reach - rects[index].y;
		rects[index].y = reach;
	}

	/* One mark a rectangle, the chosen part's over the rest's. */
	for (index = 0; index < count; index++) {
		mark = &tree->marks[tree->mark_count++];
		mark->node = start;
		mark->rect = rects[index];
		mark->ground = index < whole ? colors->ground : colors->focus_ground;
		mark->ink = index < whole ? colors->ink : colors->focus_ink;
		mark->caret = 0;
	}

	/* The ground is drawn in the underline's place. */
	tree->composition_marked = 1;
	tree->composition_ink = colors->ink;
}

/*
 * Gives a tree of a document what a kana input's caret is a block in
 * (form_caret_block): the text control, or, for an editing host, the mark of
 * the character its caret covers, or that it stands at its line's end.  Comes
 * after page_compose_marks, which starts the tree's marks again.
 */
void
page_caret_block(
	struct page *page,
	struct layout_tree *tree,
	const struct dom_document *document)
{
	struct dom_element *target;
	int kind;

	/* The usual caret until something takes a block. */
	tree->caret_block_control = NULL;
	tree->caret_block_end = 0;

	/* What takes one, of this tree's document. */
	target = form_caret_block(page);
	if (target == NULL || target->node.document != document)
		return;

	/* A text control draws it as it draws its text. */
	kind = dom_control_kind(target);
	if (kind != DOM_CONTROL_NONE) {
		tree->caret_block_control = target;
		return;
	}

	/* An editing host's is a mark on the text. */
	editing_caret_block(page, tree, target);
}

/*
 * Marks the character the caret of the focused editing host covers, filled
 * with the caret's color and read in the ink that suits it, or notes that the
 * caret stands at its line's end.  Nothing where the line is vertical or the
 * caret's color does not show.
 */
static void
editing_caret_block(
	struct page *page,
	struct layout_tree *tree,
	struct dom_element *host)
{
	const struct layout_box *box;
	struct layout_finder find;
	struct layout_rect caret;
	struct layout_rect glyph;
	struct layout_mark *mark;
	struct bind_window *window;
	struct dom_element *element;
	struct dom_element *owner;
	struct dom_node *start;
	struct dom_node *end;
	struct dom_node *text;
	uint32_t start_offset;
	uint32_t end_offset;
	uint32_t color;
	layout_unit least;
	int backward;
	int found;

	/* The collapsed selection in the host, as form_caret_block saw it. */
	window = page->window;
	if (host->node.document != page->document)
		window = host->node.document->view;

	/* The selection's ends. */
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return;

	/* It is still in the host. */
	owner = page_editing_host_of_node(start);
	if (owner != host)
		return;

	/* The caret's element, whose box its color comes from. */
	element = NULL;
	if (start->type == DOM_ELEMENT)
		element = (struct dom_element *)start;
	else if (start->parent != NULL && start->parent->type == DOM_ELEMENT)
		element = (struct dom_element *)start->parent;

	/* A caret with no element has no box to take a color from. */
	if (element == NULL)
		return;

	/* The element's box, or else the host's. */
	editing_finder(page, tree, &find);
	box = find.lookup(find.context, &element->node);
	if (box == NULL)
		box = find.lookup(find.context, &host->node);

	/* No box, or text running downward, keeps the usual caret. */
	if (box == NULL || box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return;

	/* A caret whose color does not show is drawn by nothing, a block included. */
	color = css_caret_color(box->style);
	found = page_box_seen(box);
	if ((color >> 24) == 0U || !found)
		return;

	/* Where the caret is, and the character it would move over on its line. */
	found = layout_caret_rect(tree, &find, start, start_offset, &caret);
	if (!found)
		return;

	/* The character the Right key would move over. */
	found = editing_caret_next(tree, &find, host, start, start_offset, &caret, &text, &glyph);
	if (!found) {
		tree->caret_block_end = 1;
		return;
	}

	/* A tree whose composed text takes every mark keeps the usual caret. */
	if (tree->mark_count >= LAYOUT_MARKS)
		return;

	/* The block is as tall as the caret, and as wide as the character, drawn over the composed text's marks. */
	mark = &tree->marks[tree->mark_count++];
	mark->node = text;
	mark->rect.x = glyph.x;
	mark->rect.width = glyph.width;
	mark->middle = glyph.x + glyph.width / 2;

	/* Over a narrower character it is half a character's size wide, away from the caret. */
	least = layout_from_px(box->style->font_size) / 2;
	if (glyph.width < least) {
		mark->rect.width = least;
		if (box->style->direction == CSS_DIRECTION_RTL || caret.x >= mark->middle)
			mark->rect.x = glyph.x + glyph.width - least;
	}

	/* Its height and its colors. */
	mark->rect.y = caret.y;
	mark->rect.height = caret.height;
	mark->ground = color;
	mark->ink = paint_contrast_ink(color);
	mark->caret = 1;
}

/*
 * Finds the character the Right key would move over from a caret in an
 * editing host, on the caret's line: the next cluster of the host's text that
 * shows with a width, whatever text node it is in.  Returns 1 with its node
 * and rectangle, or 0 when the line ends at the caret.
 */
static int
editing_caret_next(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_element *host,
	struct dom_node *node,
	uint32_t offset,
	const struct layout_rect *caret,
	struct dom_node **text,
	struct layout_rect *rect)
{
	const struct dom_character_data *data;
	const struct layout_box *box;
	struct layout_rect piece;
	struct dom_node *current;
	layout_unit em;
	size_t from;
	size_t end;
	size_t count;
	unsigned nodes;
	unsigned clusters;
	int seen;
	int same;
	int inside;

	/* A caret in a text node starts there; one between nodes starts at the node after it. */
	from = 0;
	if (node->type == DOM_TEXT) {
		current = node;
		from = offset;
	} else {
		current = editing_child(node, offset);
		if (current == NULL)
			current = editing_after(node);
	}

	/* The nodes of the host from there on, in tree order. */
	clusters = 0;
	for (nodes = 0; current != NULL && nodes < EDITING_CARET_NODES; nodes++) {
		inside = editing_inside(&host->node, current);
		if (!inside)
			return 0;

		/* A node that is no text is passed, its children looked at. */
		if (current->type != DOM_TEXT) {
			current = editing_next(current);
			continue;
		}

		/* A text with no box, or one not seen, shows nothing. */
		box = find->lookup(find->context, current);
		seen = 0;
		if (box != NULL && box->kind == LAYOUT_TEXT)
			seen = page_box_seen(box);

		/* Its clusters from where the walk is. */
		data = (const struct dom_character_data *)current;
		while (seen &&
		       from < data->data.length &&
		       clusters < EDITING_CARET_CLUSTERS) {
			clusters++;
			end = text_cluster_end(data->data.data, data->data.length, from);
			count = layout_text_rects(tree, find, current, from, end, &piece, 1);
			if (count == 1 && piece.width >= LAYOUT_UNIT) {
				same = editing_same_line(caret, &piece);
				if (!same)
					return 0;

				/* A tab is no wider than a character, kept on the caret's side. */
				if (data->data.data[from] == 0x09U) {
					em = layout_from_px(box->style->font_size);
					if (piece.width > em) {
						if (em < LAYOUT_UNIT) {
							from = end;
							continue;
						}

						/* Kept on the caret's side. */
						if (caret->x >= piece.x + piece.width / 2)
							piece.x = piece.x + piece.width - em;

						/* One character wide. */
						piece.width = em;
					}
				}

				/* The first cluster that shows. */
				*text = current;
				*rect = piece;
				return 1;
			}

			/* The next cluster. */
			from = end;
		}

		/* The next node, from its start. */
		from = 0;
		current = editing_next(current);
	}

	/* Nothing more in the host. */
	return 0;
}

/* Tells whether a character stands on the caret's line: their heights overlap by more than half the lesser. */
static int
editing_same_line(
	const struct layout_rect *caret,
	const struct layout_rect *glyph)
{
	layout_unit top;
	layout_unit bottom;
	layout_unit lesser;

	/* What both cover, up and down. */
	top = caret->y;
	if (glyph->y > top)
		top = glyph->y;

	/* And down. */
	bottom = caret->y + caret->height;
	if (glyph->y + glyph->height < bottom)
		bottom = glyph->y + glyph->height;

	/* The lesser of their heights. */
	lesser = caret->height;
	if (glyph->height < lesser)
		lesser = glyph->height;

	/* On the same line when more than half of the lesser height overlaps. */
	if ((bottom - top) * 2 > lesser)
		return 1;

	/* On another line. */
	return 0;
}

/*
 * Adds to a display list just made of a document the line under the text an
 * input method composes in it, and the highlight of its selected text, or the
 * caret of a selection collapsed in the focused editing host, while the view
 * has its program's focus.  Composed text the tree marks on its grounds
 * (page_compose_marks) has no line and no highlight, and its caret takes its
 * ink, or is left out where the input method shows none.
 */
int
page_paint_editing(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct dom_document *document)
{
	struct bind_window *window;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	size_t first;
	uint32_t ink;
	int marked;
	int backward;
	int found;
	int under;
	int error;

	/* The window of the document, which keeps what this paint draws of its selection (nothing until it does). */
	window = page->window;
	if (document != page->document)
		window = document->view;
	bind_selection_drawn(window, NULL, 0, NULL, 0);

	/* Only while the view has the focus. */
	if (!page->window_focused)
		return 0;

	/* The line under what is composed, unless it shows on its grounds or bare. */
	marked = tree->composition_marked;
	if (page->editing.composing && !marked && !page->editing.bare) {
		found = bind_composition_points(window, &start, &start_offset, &end, &end_offset);
		if (found) {
			error = editing_paint_range(page, list, tree, start, start_offset, end, end_offset, 1, NULL);
			if (error != 0)
				return error;
		}
	}

	/* The selection of the document. */
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return 0;

	/* A caret, or a highlight. */
	first = list->items.count;
	error = 0;
	under = 0;
	if (marked) {
		/* The chosen part shows by its ground; else the input method's cursor, if it shows. */
		ink = tree->composition_ink;
		if (start == end &&
		    start_offset == end_offset &&
		    page->editing.caret)
			error = editing_paint_caret(page, list, tree, start, start_offset, ink);
	} else if (start == end && start_offset == end_offset) {
		error = editing_paint_caret(page, list, tree, start, start_offset, 0);
	} else {
		error = editing_paint_selection(page, list, tree, document, start, start_offset, end, end_offset, &under);
	}
	if (error != 0)
		return error;

	/* What was drawn, when anything was (a kana input's caret over a character is drawn with the text, a selection under a search's marks by them). */
	if (list->items.count != first || tree->selection_texts.count != 0 || under || (list->caret_blocked && start == end && start_offset == end_offset))
		bind_selection_drawn(window, start, start_offset, end, end_offset);

	/* Succeeded: the selection is shown. */
	return 0;
}

/*
 * Has the page paint again: the selection of one of its documents changed
 * (bind_host.selection_changed).
 */
void
page_selection_changed(
	void *context)
{
	struct page *page;

	/* A new generation of what is painted over the page. */
	page = context;
	page->focus_generation++;

	/* The content of an element with content-visibility auto that the selection reached is shown at once, and is judged by its place when the selection left it. */
	if (page->auto_count != 0)
		(void)page_auto_judge(page, 0);
}

/*
 * Tells whether what a box holds is seen: it is visible, and neither it nor a
 * box around it has no opacity.
 */
int
page_box_seen(
	const struct layout_box *box)
{
	const struct layout_box *up;

	/* Hidden text is not seen (visibility is inherited, so the box's own tells). */
	if (box->style->visibility != 0)
		return 0;

	/* Nor what is inside a box of no opacity (one in the top layer has none above it, as the painting has). */
	for (up = box; up != NULL; up = layout_above(up)) {
		if (up->style->opacity <= EDITING_OPACITY_NONE)
			return 0;
	}

	/* Seen. */
	return 1;
}

/*
 * Reads the non-collapsed editable selection within an editing host.
 *
 * Appends the selected text to text when non-NULL and stores the endpoints
 * when their output pointers are non-NULL.  Leaves text empty and endpoints
 * NULL when the selection is absent, collapsed, or outside editable content
 * of host.
 */
int
page_editing_selection(
	struct page *page,
	struct dom_element *host,
	struct wb_units *text,
	struct dom_node **start,
	uint32_t *start_offset,
	struct dom_node **end,
	uint32_t *end_offset)
{
	struct dom_node *sel_start;
	struct dom_node *sel_end;
	uint32_t sel_start_offset;
	uint32_t sel_end_offset;
	struct dom_element *start_host;
	struct dom_element *end_host;
	struct bind_window *window;
	int backward;
	int found;
	int error;

	/* Clears output pointers up front. */
	if (start != NULL)
		*start = NULL;
	if (start_offset != NULL)
		*start_offset = 0U;
	if (end != NULL)
		*end = NULL;
	if (end_offset != NULL)
		*end_offset = 0U;

	/* Queries the document selection for non-collapsed endpoints. */
	window = page_input_window(page, &host->node);
	found = bind_selection_points(window, &sel_start, &sel_start_offset, &sel_end, &sel_end_offset, &backward);
	if (!found)
		return 0;
	if (sel_start == sel_end && sel_start_offset == sel_end_offset)
		return 0;

	/* Confirms both endpoints belong to editable content of host. */
	start_host = page_editing_host_of_node(sel_start);
	if (start_host != host)
		return 0;
	end_host = page_editing_host_of_node(sel_end);
	if (end_host != host)
		return 0;

	/* Publishes the verified endpoints. */
	if (start != NULL)
		*start = sel_start;
	if (start_offset != NULL)
		*start_offset = sel_start_offset;
	if (end != NULL)
		*end = sel_end;
	if (end_offset != NULL)
		*end_offset = sel_end_offset;

	/* Reads the selected text when requested by the caller. */
	if (text != NULL) {
		error = bind_selection_text(window, text);
		if (error != 0)
			return error;
	}

	/* Succeeded: host selection was read. */
	return 0;
}

/*
 * Deletes the selected range of an editing host for a cut.
 *
 * A user-initiated cut (script == 0) fires a cancelable beforeinput event
 * with inputType "deleteByCut" before deleting; a script-initiated cut
 * (execCommand) skips beforeinput and fires only input after deleting.
 */
int
page_editing_cut(
	struct page *page,
	struct dom_element *host,
	int script)
{
	struct vm_cell *range;
	int canceled;
	int takes;
	int error;

	/* Ends any active IME composition before mutating the host. */
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* Verifies that host still accepts editing after compositionend. */
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* Fires cancelable beforeinput for user-initiated cut only. */
	if (!script) {
		range = NULL;
		error = vm_heap_add_root(page->heap, &range);
		if (error != 0)
			return error;
		error = editing_target(page, host, BIND_EDIT_CUT, &range);

		canceled = 1;
		if (error == 0 && range != NULL)
			error = editing_before(page, host, BIND_EDIT_CUT, NULL, 0, range, &canceled);
		vm_heap_remove_root(page->heap, &range);
		if (error != 0)
			return error;
		if (canceled)
			return 0;

		/* Re-checks host ownership after beforeinput listeners ran. */
		takes = editing_takes(page, host);
		if (!takes)
			return 0;
	}

	/* Deletes the selected range and fires input with deleteByCut. */
	error = editing_change(page, host, BIND_EDIT_CUT, NULL, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: the cut deletion completed. */
	return 0;
}

/*
 * Pastes what was copied into an editing host that has the focus, as one edit:
 * beforeinput (which can cancel it), textInput, the DOM and input, with
 * insertFromPaste.  A rich host takes the HTML form when there is one (the plain
 * text when nothing of the HTML can be put in), a plaintext-only one the plain
 * text.  The input events of a rich host carry the forms in one DataTransfer.
 * A composition ends first.
 */
int
page_editing_paste(
	struct page *page,
	struct dom_element *host,
	const struct bind_clipboard_data *data)
{
	int error;

	/* The forms go in as a paste. */
	error = editing_paste(page, host, data, BIND_EDIT_PASTE);
	return error;
}

/*
 * Puts the text of a drag into an editing host that has the focus, at the
 * caret, as a paste goes in but with insertFromDrop.
 */
int
page_editing_drop(
	struct page *page,
	struct dom_element *host,
	const struct bind_clipboard_data *data)
{
	int error;

	/* The forms go in as a drop. */
	error = editing_paste(page, host, data, BIND_EDIT_DROP);
	return error;
}

/*
 * Takes the dragged selection out of the editing host it came from, for a
 * move: a cancelable beforeinput and input with deleteByDrag.  The host need
 * not have the focus any more (it may have gone to the drop's target).
 */
int
page_editing_drag_out(
	struct page *page,
	struct dom_element *host)
{
	struct vm_cell *range;
	int canceled;
	int shown;
	int error;

	/* What an input method composes ends first. */
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* Only a host still shown and still edited. */
	shown = editing_reachable(page, host);
	if (!shown || dom_editing_host_of(host) != host)
		return 0;

	/* The host and the range the deletion reaches are kept alive across the listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
		return error;
	}

	/* beforeinput, which may keep the text where it was: the drop then copies it. */
	error = editing_target(page, host, BIND_EDIT_CUT, &range);
	canceled = 1;
	if (error == 0 && range != NULL)
		error = editing_before(page, host, BIND_EDIT_DRAG, NULL, 0, range, &canceled);

	/* The deletion and input, when the host is still there after the listeners. */
	shown = editing_reachable(page, host);
	if (error == 0 && !canceled && shown && dom_editing_host_of(host) == host)
		error = editing_change(page, host, BIND_EDIT_DRAG, NULL, NULL, 0);
	vm_heap_remove_root(page->heap, &range);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;

	/* Succeeded: the selection is moved out, or left. */
	return 0;
}

/* Puts copied or dragged forms into the focused host as one edit (BIND_EDIT_PASTE or BIND_EDIT_DROP). */
static int
editing_paste(
	struct page *page,
	struct dom_element *host,
	const struct bind_clipboard_data *data,
	int edit)
{
	const struct browser_clipboard_item *plain;
	const struct browser_clipboard_item *markup;
	const struct wb_units *pasted;
	struct wb_units text;
	struct wb_units html;
	int takes;
	int error;

	/* The forms the host can use. */
	plain = bind_clipboard_data_find(data, bind_clipboard_types[BIND_CLIPBOARD_PLAIN]);
	markup = NULL;
	if (!dom_element_editing_plain(host))
		markup = bind_clipboard_data_find(data, bind_clipboard_types[BIND_CLIPBOARD_HTML]);
	if (plain == NULL && markup == NULL)
		return 0;

	/* Their units. */
	wb_units_init(&text);
	wb_units_init(&html);
	error = 0;
	if (plain != NULL)
		error = wb_utf8_to_units(plain->data, plain->length, &text);
	if (error == 0 && markup != NULL)
		error = wb_utf8_to_units(markup->data, markup->length, &html);
	if (error != 0) {
		wb_units_release(&html);
		wb_units_release(&text);
		return error;
	}
	pasted = NULL;
	if (html.length != 0U)
		pasted = &html;

	/* The host is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0) {
		wb_units_release(&html);
		wb_units_release(&text);
		return error;
	}

	/* What an input method composes ends first. */
	error = page_editing_end(page, PAGE_EDITING_END);

	/* The edit, when the host still accepts editing after compositionend. */
	takes = 0;
	if (error == 0)
		takes = editing_takes(page, host);

	/* The DataTransfer of the events, kept across the listeners. */
	if (takes) {
		error = vm_heap_add_root(page->heap, &page->paste_transfer);
		if (error == 0) {
			error = editing_transfer(page, host, data);

			/* The events and the change. */
			if (error == 0)
				error = editing_type(page, host, edit, &text, pasted);
			vm_heap_remove_root(page->heap, &page->paste_transfer);
			page->paste_transfer = NULL;
		}
	}

	/* The host and the units are let go. */
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	wb_units_release(&html);
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: what was copied is pasted, or nothing took it. */
	return 0;
}

/*
 * Makes the DataTransfer that the input events of a paste into rich text
 * carry, in the page's paste_transfer; it stays NULL for a host of plain
 * text, which is told the text, and where nobody listens to beforeinput or
 * input.
 */
static int
editing_transfer(
	struct page *page,
	struct dom_element *host,
	const struct bind_clipboard_data *data)
{
	struct bind_window *window;
	int wanted;
	int plain;
	int error;

	/* A host of plain text is told its text alone. */
	plain = dom_element_editing_plain(host);
	if (plain)
		return 0;

	/* Nobody to read it. */
	window = page_input_window(page, &host->node);
	wanted = bind_event_wanted(window, &host->node, "beforeinput");
	if (!wanted)
		wanted = bind_event_wanted(window, &host->node, "input");
	if (!wanted)
		return 0;

	/* The forms pasted. */
	error = bind_clipboard_transfer(window, data, &page->paste_transfer);
	if (error != 0)
		return error;

	/* Succeeded: the events have it. */
	return 0;
}

/*
 * Finds the editing host in document that holds the current editable selection.
 *
 * Returns the host only when the document has an active selection whose start
 * and end both lie inside editable content of the same editing host; returns
 * NULL otherwise.
 */
struct dom_element *
page_editing_target_host(
	struct page *page,
	const struct dom_document *document)
{
	struct bind_window *window;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	struct dom_element *start_host;
	struct dom_element *end_host;
	int backward;
	int found;

	/* Resolves the window that holds document's selection. */
	window = page->window;
	if (document != page->document)
		window = document->view;
	if (window == NULL)
		return NULL;

	/* Requires an active selection inside document. */
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return NULL;

	/* Confirms both selection endpoints belong to the same editing host in document. */
	start_host = page_editing_host_of_node(start);
	if (start_host == NULL || start_host->node.document != document)
		return NULL;
	end_host = page_editing_host_of_node(end);
	if (end_host != start_host)
		return NULL;

	/* Reports the resolved editing host. */
	return start_host;
}

/*
 * Executes a script-initiated edit that takes no text (a deletion, a
 * formatting of the selection, a paragraph or line break) in an editing host.
 *
 * Ends any active IME composition first, skips beforeinput, applies the edit,
 * and fires input only when the DOM changed.  Sets *done to 1 when the host
 * remains editable with a selection inside it even if nothing changed.
 */
int
page_editing_exec_edit(
	struct page *page,
	struct dom_element *host,
	int edit,
	int *done)
{
	struct dom_element *target;
	int connected;
	int error;

	/* Clears the completion flag up front. */
	*done = 0;

	/* Ends any active IME composition before mutating the host. */
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* Re-verifies that host is still connected and owns the editable selection. */
	connected = dom_is_connected(&host->node);
	if (!connected)
		return 0;
	target = page_editing_target_host(page, host->node.document);
	if (target != host)
		return 0;

	/* Applies the edit and fires input if the DOM changed. */
	*done = 1;
	error = editing_change(page, host, edit, NULL, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: the script's edit completed. */
	return 0;
}

/*
 * Executes a script-initiated insertText command in an editing host.
 *
 * Ends any active IME composition first, skips beforeinput, splits multi-line
 * text on CR/LF/CRLF into text inserts and paragraph splits, and fires input
 * for each step that mutates the DOM.  Re-verifies host connectivity before
 * every step so a listener that removes the host stops further mutation.
 */
int
page_editing_exec_insert_text(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text,
	int *done)
{
	struct bind_window *window;
	struct dom_element *target;
	size_t index;
	size_t segment_start;
	size_t segment_length;
	int connected;
	int changed;
	int error;

	/* Clears the completion flag up front. */
	*done = 0;

	/* Ends any active IME composition before mutating the host. */
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* Re-verifies that host is still connected and owns the editable selection. */
	connected = dom_is_connected(&host->node);
	if (!connected)
		return 0;
	target = page_editing_target_host(page, host->node.document);
	if (target != host)
		return 0;

	/* Marks the command as handled for this editing host. */
	*done = 1;
	window = page_input_window(page, &host->node);

	/* Handles an empty value: deletes any non-collapsed selection and fires input with empty string data. */
	if (text == NULL || text->length == 0) {
		error = bind_editing_apply(window, &host->node, BIND_EDIT_INSERT, editing_empty, 0, &changed);
		if (error != 0)
			return error;
		if (changed) {
			error = editing_input(page, host, BIND_EDIT_INSERT, editing_empty, 0, 0);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* Inserts each text segment and splits a paragraph for each CR, LF, or CRLF line break. */
	index = 0;
	while (index < text->length) {
		connected = dom_is_connected(&host->node);
		if (!connected)
			return 0;
		target = page_editing_target_host(page, host->node.document);
		if (target != host)
			return 0;

		/* Scans a contiguous run of non-newline UTF-16 units. */
		segment_start = index;
		while (index < text->length && text->data[index] != 0x0aU && text->data[index] != 0x0dU)
			index++;
		segment_length = index - segment_start;
		if (segment_length > 0) {
			error = bind_editing_apply(window, &host->node, BIND_EDIT_INSERT, text->data + segment_start, segment_length, &changed);
			if (error != 0)
				return error;
			if (changed) {
				error = editing_input(page, host, BIND_EDIT_INSERT, text->data + segment_start, segment_length, 0);
				if (error != 0)
					return error;
			}
			continue;
		}

		/* Consumes one line break (CRLF counts as one) and splits the paragraph. */
		if (text->data[index] == 0x0dU && index + 1U < text->length && text->data[index + 1U] == 0x0aU)
			index += 2U;
		else
			index++;
		error = bind_editing_apply(window, &host->node, BIND_EDIT_PARAGRAPH, NULL, 0, &changed);
		if (error != 0)
			return error;
		if (changed) {
			error = editing_input(page, host, BIND_EDIT_INSERT, NULL, 0, 0);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the script text insertion completed. */
	return 0;
}

/*
 * Executes a script-initiated insertHTML command in an editing host.
 *
 * Ends any active IME composition first, skips beforeinput, parses and inserts
 * the HTML fragment through the editing hook (keeping <script> elements marked
 * already-started and stripping <style>), and fires input with empty inputType
 * and NULL data.
 */
int
page_editing_exec_insert_html(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *html,
	int *done)
{
	struct bind_window *window;
	struct dom_element *target;
	const uint16_t *data;
	size_t length;
	int connected;
	int changed;
	int error;

	/* Clears the completion flag up front. */
	*done = 0;

	/* Ends any active IME composition before mutating the host. */
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* Re-verifies that host is still connected and owns the editable selection. */
	connected = dom_is_connected(&host->node);
	if (!connected)
		return 0;
	target = page_editing_target_host(page, host->node.document);
	if (target != host)
		return 0;

	/* Applies the HTML insertion through the editing hook. */
	*done = 1;
	data = editing_empty;
	length = 0;
	if (html != NULL && html->length > 0) {
		data = html->data;
		length = html->length;
	}
	window = page_input_window(page, &host->node);
	error = bind_editing_apply(window, &host->node, BIND_EDIT_INSERT_HTML, data, length, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;

	/* Fires input with empty inputType and NULL data. */
	error = editing_input(page, host, BIND_EDIT_INSERT_HTML, NULL, 0, 0);
	if (error != 0)
		return error;

	/* Succeeded: the HTML insertion completed. */
	return 0;
}

/*
 * Fires the keydown or keyup of the key named "Process", of keyCode 229, which
 * an input method's composition and commit are told between: it types nothing
 * of its own, and what a listener does to it is not looked at.
 */
int
page_process_key(
	struct page *page,
	const char *type)
{
	struct bind_key key;
	int canceled;
	int error;

	/* The key that types nothing of its own. */
	memset(&key, 0, sizeof(key));
	key.key = "Process";
	key.code = "";
	error = page_key_event(page, type, &key, &canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the key. */
	return 0;
}

/* Tells whether the input method's text still goes to a host after the page's listeners ran: it is shown, editable and has the focus. */
static int
editing_takes(
	struct page *page,
	const struct dom_element *host)
{
	struct dom_element *now;

	/* The host found now. */
	now = page_editing_host(page);
	if (now != host)
		return 0;

	/* The host takes it still. */
	return 1;
}

/* Tells whether an editing host's window can be told of an event: the element is in its document, which the page shows. */
static int
editing_reachable(
	struct page *page,
	const struct dom_element *host)
{
	int connected;
	int shown;

	/* Still in the document. */
	connected = dom_is_connected(&host->node);
	if (!connected)
		return 0;

	/* The page's own document stays; an iframe's goes with it. */
	if (host->node.document == page->document)
		return 1;
	(void)page_frame_owner(page, host->node.document, &shown);
	return shown;
}

/* Tells whether a node is a host or inside it. */
static int
editing_inside(
	const struct dom_node *host,
	const struct dom_node *node)
{
	const struct dom_node *walk;

	/* The node and its ancestors, the host among them or not. */
	for (walk = node; walk != NULL; walk = walk->parent) {
		if (walk == host)
			return 1;
	}

	/* Outside the host. */
	return 0;
}

/*
 * Finds the caret of a host's selection for the input method: its node and the
 * offsets where the text before it ends and the text after it starts, apart
 * from each other only around a composition.  0 when there is nothing to tell:
 * no caret in the host, a selection, or a composed text no longer where it was
 * put.
 */
static int
editing_context_place(
	struct page *page,
	struct dom_element *host,
	struct dom_node **node,
	size_t *before,
	size_t *after)
{
	const struct dom_character_data *data;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	size_t length;
	size_t cursor;
	int backward;
	int composing;
	int inside;
	int found;
	int differs;

	/* Both ends of the selection in the host. */
	found = bind_selection_points(page_input_window(page, &host->node), &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return 0;

	/* Both inside it. */
	inside = editing_inside(&host->node, start);
	if (inside)
		inside = editing_inside(&host->node, end);

	/* One of them is outside. */
	if (!inside)
		return 0;

	/* While composing, the selection is the composed text's cursor, which stands a way into that text. */
	composing = 0;
	if (page->editing.composing && page->editing.host == host)
		composing = 1;

	/* The composed text before the caret's place in it, and after. */
	if (composing) {
		cursor = page->editing.cursor;
		if (page->editing.cursor_begin > cursor)
			cursor = page->editing.cursor_begin;

		/* The composed text is in a text node. */
		if (end->type != DOM_TEXT && end->type != DOM_CDATA_SECTION)
			return 0;

		/* The node holds it where the caret says. */
		data = (const struct dom_character_data *)end;
		length = page->editing.composed.length;
		if (end_offset < cursor ||
		    end_offset - cursor > data->data.length ||
		    length > data->data.length - (end_offset - cursor))
			return 0;

		/* Its units are still the composed ones. */
		differs = 0;
		if (length != 0)
			differs = memcmp(data->data.data + (end_offset - cursor), page->editing.composed.data, length * sizeof(uint16_t));

		/* The page changed the text itself. */
		if (differs != 0)
			return 0;

		/* The part before the composed text, and the part after it. */
		*node = end;
		*before = end_offset - cursor;
		*after = end_offset - cursor + length;
		return 1;
	}

	/* A selection has no caret. */
	if (start != end || start_offset != end_offset)
		return 0;

	/* The caret's place. */
	*node = start;
	*before = start_offset;
	*after = start_offset;

	/* Succeeded: the caret. */
	return 1;
}

/*
 * Lists the parts of the texts to tell on one side of the caret, going away
 * from it (forward 0: backward), up to limit units.  offset is the caret's in
 * node, in units of a text or in children of an element.  Gives how many spans
 * were listed; *total is their units.
 */
static size_t
editing_context_spans(
	struct editing_walk *walk,
	const struct dom_node *node,
	size_t offset,
	int forward,
	size_t limit,
	struct editing_span *spans,
	size_t *total)
{
	const struct dom_character_data *data;
	const struct dom_node *container;
	const struct dom_node *candidate;
	const struct dom_node *found;
	size_t count;
	size_t length;
	size_t from;
	size_t to;
	size_t index;
	unsigned nodes;

	/* The part of the caret's own text, or the child beside the caret among an element's children. */
	*total = 0;
	count = 0;
	nodes = 0;
	found = NULL;
	if (node->type == DOM_TEXT || node->type == DOM_CDATA_SECTION) {
		found = node;
		container = node->parent;
		candidate = NULL;
	} else {
		container = node;
		candidate = node->first_child;
		for (index = 0; index < offset && candidate != NULL; index++)
			candidate = candidate->next;

		/* Going back, the child before the caret's place. */
		if (!forward)
			candidate = candidate != NULL ? candidate->previous : node->last_child;

		/* None before the first. */
		if (!forward && offset == 0)
			candidate = NULL;

		/* The first text from there. */
		found = editing_context_text(walk, container, candidate, forward, &nodes);
	}

	/* Each text in turn, cut to the limit, a surrogate pair kept whole. */
	while (found != NULL &&
	       count < EDITING_CONTEXT_NODES &&
	       *total < limit) {
		data = (const struct dom_character_data *)found;
		from = 0;
		to = data->data.length;
		if (found == node) {
			if (forward)
				from = offset < to ? offset : to;
			else
				to = offset < to ? offset : to;
		}

		/* Its units, within the limit. */
		length = to - from;
		if (length > limit - *total) {
			length = limit - *total;
			if (forward) {
				to = from + length;
				if (to > from &&
				    data->data.data[to - 1U] >= 0xd800U &&
				    data->data.data[to - 1U] <= 0xdbffU)
					to--;
			} else {
				from = to - length;
				if (from < to &&
				    data->data.data[from] >= 0xdc00U &&
				    data->data.data[from] <= 0xdfffU)
					from++;
			}

			/* This is the last span. */
			limit = *total;
		}

		/* Lists it. */
		if (to > from) {
			spans[count].text = data;
			spans[count].from = from;
			spans[count].to = to;
			count++;
			*total += to - from;
		}

		/* No more is told. */
		if (*total >= limit)
			break;

		/* The next text. */
		container = found->parent;
		candidate = forward ? found->next : found->previous;
		found = editing_context_text(walk, container, candidate, forward, &nodes);
	}

	/* The spans listed. */
	return count;
}

/*
 * Gives the next text going forward (or back) from candidate, a child of
 * container, or from the end of container's children when candidate is NULL;
 * NULL where the run the caret is in ends.
 */
static const struct dom_node *
editing_context_text(
	struct editing_walk *walk,
	const struct dom_node *container,
	const struct dom_node *candidate,
	int forward,
	unsigned *nodes)
{
	int in_line;
	int ends;

	/* In the order of the tree, into inline elements and out of them. */
	for (;;) {
		if (candidate == NULL) {
			if (container == NULL ||
			    container == &walk->host->node ||
			    container->type != DOM_ELEMENT)
				return NULL;

			/* Out of an element only when it is inline. */
			in_line = editing_context_inline(walk, (struct dom_element *)container);
			if (!in_line)
				return NULL;

			/* On beside it. */
			candidate = forward ? container->next : container->previous;
			container = container->parent;
			continue;
		}

		/* A bound on the nodes stepped over. */
		(*nodes)++;
		if (*nodes > EDITING_CONTEXT_NODES)
			return NULL;

		/* A text is the next one. */
		if (candidate->type == DOM_TEXT || candidate->type == DOM_CDATA_SECTION)
			return candidate;

		/* Into an element that keeps the run. */
		if (candidate->type == DOM_ELEMENT) {
			ends = editing_context_ends(walk, (struct dom_element *)candidate);
			if (ends)
				return NULL;

			/* Its children, from the near end. */
			container = candidate;
			candidate = forward ? candidate->first_child : candidate->last_child;
			continue;
		}

		/* Any other node is passed. */
		candidate = forward ? candidate->next : candidate->previous;
	}
}

/* Tells whether an element is drawn in the line of its text (inline, or no box of its own); 0 too when it cannot be asked. */
static int
editing_context_inline(
	struct editing_walk *walk,
	struct dom_element *element)
{
	int error;

	/* No more elements are asked once the bound is reached. */
	if (walk->styles == 0U)
		return 0;

	/* One more element asked. */
	walk->styles--;

	/* The style as it stands, without a new layout. */
	error = page_cascaded_style(walk->page, element, walk->style);
	if (error != 0)
		return 0;

	/* Succeeded: whether it stays in the line. */
	if (walk->style->display == CSS_DISPLAY_INLINE)
		return 1;

	/* No box of its own keeps it in the line too. */
	if (walk->style->display == CSS_DISPLAY_CONTENTS)
		return 1;

	/* A box of its own ends the line. */
	return 0;
}

/* Tells whether an element met on the way ends the run: a line break, what is drawn whole, what is not edited, or a block. */
static int
editing_context_ends(
	struct editing_walk *walk,
	struct dom_element *element)
{
	static const int whole[] = { DOM_TAG_BR, DOM_TAG_IMG, DOM_TAG_VIDEO, DOM_TAG_AUDIO, DOM_TAG_CANVAS, DOM_TAG_IFRAME, DOM_TAG_OBJECT, DOM_TAG_EMBED };
	size_t index;
	int control;
	int editable;
	int in_line;

	/* An element of another kind than HTML's is a picture or a formula; a form control keeps its own text. */
	if (element->ns != DOM_NS_HTML)
		return 1;

	/* A form control keeps its own text. */
	control = dom_control_kind(element);
	if (control != DOM_CONTROL_NONE)
		return 1;

	/* So is what is drawn whole. */
	for (index = 0; index < sizeof(whole) / sizeof(whole[0]); index++) {
		if (element->tag == whole[index])
			return 1;
	}

	/* What is not edited, and a block. */
	editable = dom_element_editable(element);
	if (!editable)
		return 1;

	/* And a block. */
	in_line = editing_context_inline(walk, element);
	return !in_line;
}

/* Appends a span's units. */
static int
editing_context_append(
	struct wb_units *units,
	const struct editing_span *span)
{
	int error;

	/* The part of the text's data. */
	error = wb_units_append(units, span->text->data.data + span->from, span->to - span->from);
	if (error != 0)
		return error;

	/* Succeeded: the units are added. */
	return 0;
}

/* Appends the text selected within a host to text (nothing for a caret, or for a selection that leaves the host). */
static int
editing_selected(
	struct page *page,
	struct dom_element *host,
	struct wb_units *text)
{
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	struct bind_window *window;
	int backward;
	int inside;
	int found;

	/* A range of the host's text. */
	window = page_input_window(page, &host->node);
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return 0;
	if (start == end && start_offset == end_offset)
		return 0;
	inside = editing_inside(&host->node, start);
	if (!inside)
		return 0;
	inside = editing_inside(&host->node, end);
	if (!inside)
		return 0;

	/* Its text, as the selection's toString gives it. */
	return bind_selection_text(window, text);
}

/* Gives the node after a node in tree order with its descendants passed over (NULL at the end of the document). */
static struct dom_node *
editing_after(
	struct dom_node *node)
{
	struct dom_node *walk;

	/* The next sibling of the node or of its nearest ancestor that has one. */
	for (walk = node; walk != NULL; walk = walk->parent) {
		if (walk->next != NULL)
			return walk->next;
	}

	/* The end. */
	return NULL;
}

/* Gives the node after a node in tree order (NULL at the end of the document). */
static struct dom_node *
editing_next(
	struct dom_node *node)
{
	/* Its first child, or what follows it. */
	if (node->first_child != NULL)
		return node->first_child;
	return editing_after(node);
}

/* Gives a node's child at an offset (NULL past the last one). */
static struct dom_node *
editing_child(
	struct dom_node *node,
	uint32_t offset)
{
	struct dom_node *child;
	uint32_t index;

	/* Counted from the first. */
	child = node->first_child;
	for (index = 0; index < offset && child != NULL; index++)
		child = child->next;

	/* The child, or none. */
	return child;
}

/* Makes the finder of a tree's boxes: the page's index for its own layout, else a search of the tree. */
static void
editing_finder(
	struct page *page,
	const struct layout_tree *tree,
	struct layout_finder *find)
{
	/* The page's own layout has an index. */
	if (tree == &page->layout) {
		find->lookup = editing_page_lookup;
		find->context = page;
		return;
	}

	/* A frame's tree is searched. */
	find->lookup = editing_box_lookup;
	find->context = (void *)tree;
}

/* Keeps a caret within a host that scrolls or clips what it holds (in the tree's coordinates). */
static void
editing_clamp(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_element *host,
	struct layout_rect *rect)
{
	const struct layout_box *box;
	struct layout_rect bounds;
	layout_unit width;
	int found;

	/* Only a box that cuts what overflows it. */
	box = find->lookup(find->context, &host->node);
	if (box == NULL)
		return;
	if (box->style->overflow_x == CSS_OVERFLOW_VISIBLE && box->style->overflow_y == CSS_OVERFLOW_VISIBLE)
		return;
	found = layout_node_bounds_from(tree, box, &host->node, &bounds);
	if (!found)
		return;

	/* Into its box, the caret's length kept (its thickness, a pixel, is not in the rectangle). */
	width = rect->width > 0 ? rect->width : LAYOUT_UNIT;
	if (rect->y + rect->height > bounds.y + bounds.height)
		rect->y = bounds.y + bounds.height - rect->height;
	if (rect->y < bounds.y)
		rect->y = bounds.y;
	if (rect->x > bounds.x + bounds.width - width)
		rect->x = bounds.x + bounds.width - width;
	if (rect->x < bounds.x)
		rect->x = bounds.x;
}

/*
 * Draws the caret of a selection collapsed in the focused editing host, a
 * pixel wide (in a vertical line a pixel tall) in the caret's color (ink when given and that color shows), cut
 * as its element is.
 */
static int
editing_paint_caret(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_node *node,
	uint32_t offset,
	uint32_t ink)
{
	struct dom_element *element;
	struct dom_element *host;
	struct dom_element *focused_host;
	const struct layout_box *box;
	struct layout_finder find;
	struct layout_rect rect;
	struct paint_around around;
	size_t first;
	uint32_t color;
	uint32_t text_color;
	uint32_t pin;
	layout_unit width;
	layout_unit em;
	int found;
	int error;

	/* A kana input's block over the next character stands for the line. */
	if (list->caret_blocked)
		return 0;

	/* Only in the host that has the focus. */
	element = NULL;
	if (node->type == DOM_ELEMENT)
		element = (struct dom_element *)node;
	else if (node->parent != NULL && node->parent->type == DOM_ELEMENT)
		element = (struct dom_element *)node->parent;
	if (element == NULL)
		return 0;
	host = dom_editing_host_of(element);
	if (host == NULL)
		return 0;
	focused_host = page_editing_host(page);
	if (host != focused_host)
		return 0;

	/* Where it is, and the box its color and clips come from. */
	editing_finder(page, tree, &find);
	found = layout_caret_rect(tree, &find, node, offset, &rect);
	if (!found)
		return 0;
	box = find.lookup(find.context, &element->node);
	if (box == NULL)
		box = find.lookup(find.context, &host->node);
	if (box == NULL)
		return 0;
	found = page_box_seen(box);
	if (!found)
		return 0;

	/* The line, moving as its box does. */
	error = paint_around_begin(list, tree, box, 1, &around);
	if (error != 0)
		return error;

	/* The caret's color. */
	color = css_caret_color(box->style);

	/* A caret on a ground takes its ink, unless it does not show at all; a kana input's block at a line's end keeps the caret's color. */
	if (ink != 0U &&
	    (color >> 24) != 0U &&
	    !tree->caret_block_end)
		color = ink;

	/* At its line's end a kana input's caret is a block one character wide, to the left of its place in a right-to-left paragraph; narrower than a pixel stays a line. */
	width = LAYOUT_UNIT;
	if (tree->caret_block_end) {
		em = layout_from_px(box->style->font_size);
		if (em >= LAYOUT_UNIT) {
			width = em;
			if (box->style->direction == CSS_DIRECTION_RTL)
				rect.x -= width;

			/* Where the text does not show, what the page shows in its place is to be seen through the block. */
			text_color = box->style->color;
			if (box->style->text_fill_set)
				text_color = box->style->text_fill_color;
			if ((text_color >> 24) == 0U)
				color = (color & 0x00ffffffU) | ((color >> 25) << 24);
		}
	}

	/* In a vertical line it lies across the line. */
	if (rect.width > 0) {
		width = rect.width;
		rect.height = LAYOUT_UNIT;
	}

	/* The line itself. */
	first = list->items.count;
	error = paint_add_rect(list, rect.x, rect.y, width, rect.height, color);
	if (error != 0)
		return error;
	pin = layout_pin_of(tree, box);
	paint_pin_items(list, first, pin);
	error = paint_around_end(list, &around, pin);
	if (error != 0)
		return error;

	/* Succeeded: the caret is drawn. */
	return 0;
}

/*
 * Highlights the selected text of a range, leaving off what a search marks in
 * the document: a mark keeps its own ground there.  *under says the search
 * has marks in it.
 */
static int
editing_paint_selection(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct dom_document *document,
	struct dom_node *start,
	uint32_t start_offset,
	struct dom_node *end,
	uint32_t end_offset,
	int *under)
{
	struct wb_vector covered;
	int error;

	/* The marks, in the order their text nodes are looked up in. */
	wb_vector_init(&covered, sizeof(struct page_find_mark));
	error = page_find_marks(page, document, &covered);
	if (error == 0 && covered.count > 1U)
		qsort(covered.items, covered.count, covered.item_size, editing_mark_order);

	/* The range around them. */
	*under = covered.count != 0;
	if (error == 0)
		error = editing_paint_range(page, list, tree, start, start_offset, end, end_offset, 0, &covered);
	wb_vector_release(&covered);
	if (error != 0)
		return error;

	/* Succeeded: the selection is highlighted. */
	return 0;
}

/* Orders two marks of a search by their text nodes' addresses, then by where they start. */
static int
editing_mark_order(
	const void *first,
	const void *second)
{
	const struct page_find_mark *left;
	const struct page_find_mark *right;

	left = first;
	right = second;
	if (left->node != right->node) {
		if ((uintptr_t)left->node < (uintptr_t)right->node)
			return -1;
		return 1;
	}
	if (left->from != right->from) {
		if (left->from < right->from)
			return -1;
		return 1;
	}

	/* Succeeded: they start together. */
	return 0;
}

/* Highlights the text and the pictures of a range from its start to its end point, or with underline draws a line under it; what covered holds is left off. */
static int
editing_paint_range(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_node *start,
	uint32_t start_offset,
	struct dom_node *end,
	uint32_t end_offset,
	int underline,
	const struct wb_vector *covered)
{
	struct dom_node *node;
	struct dom_node *stop;
	size_t from;
	size_t to;
	unsigned texts;
	unsigned looked;
	unsigned most;
	unsigned reach;
	int picture;
	int drawn;
	int error;

	/* A frame's tree is searched for each node, so fewer of them are highlighted and looked at. */
	most = EDITING_FRAME_TEXTS_MAX;
	reach = EDITING_FRAME_TEXTS_MAX;
	if (tree == &page->layout) {
		most = EDITING_TEXTS_MAX;
		reach = EDITING_TEXTS_MAX * EDITING_LOOKED;
	}

	/* The first node of the range, and the first one past it (a text node at the end is itself the last). */
	node = start;
	if (start->type != DOM_TEXT) {
		node = editing_child(start, start_offset);
		if (node == NULL)
			node = editing_after(start);
	}
	stop = NULL;
	if (end->type != DOM_TEXT) {
		stop = editing_child(end, end_offset);
		if (stop == NULL)
			stop = editing_after(end);
	}

	/* Each text node of it, its part inside the range, and each picture. */
	texts = 0;
	looked = 0;
	while (node != NULL && node != stop && texts < most && looked < reach) {
		if (node->type == DOM_TEXT) {
			from = 0;
			if (node == start)
				from = start_offset;
			to = ((const struct dom_character_data *)node)->data.length;
			if (node == end)
				to = end_offset;
			error = editing_paint_uncovered(page, list, tree, node, from, to, underline, covered, &drawn);
			if (error != 0)
				return error;
			if (drawn)
				texts++;
			looked++;
			if (node == end)
				break;
		} else if (!underline) {
			/* A picture is highlighted whole. */
			picture = editing_is_picture(node);
			if (picture) {
				error = editing_paint_picture(page, list, tree, node, &drawn);
				if (error != 0)
					return error;
				if (drawn)
					texts++;
				looked++;
			}
		}
		node = editing_next(node);
	}

	/* Succeeded: the range is highlighted. */
	return 0;
}

/*
 * Highlights the parts of a text node from from to to that covered (marks of
 * a search in editing_mark_order, or NULL) does not hold; *drawn says one of
 * them was.
 */
static int
editing_paint_uncovered(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_node *node,
	size_t from,
	size_t to,
	int underline,
	const struct wb_vector *covered,
	int *drawn)
{
	const struct page_find_mark *marks;
	size_t count;
	size_t low;
	size_t high;
	size_t middle;
	size_t cut;
	int piece;
	int error;

	/* The node's first mark. */
	marks = NULL;
	count = 0;
	if (covered != NULL) {
		marks = covered->items;
		count = covered->count;
	}
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if ((uintptr_t)marks[middle].node < (uintptr_t)node)
			low = middle + 1U;
		else
			high = middle;
	}

	/* A node without one is highlighted as it is. */
	if (low >= count || marks[low].node != node) {
		error = editing_paint_text(page, list, tree, node, from, to, underline, drawn);
		if (error != 0)
			return error;
		return 0;
	}

	/* The part before each of its marks, then the part after the last. */
	*drawn = 0;
	while (from < to) {
		cut = to;
		if (low < count && marks[low].node == node && marks[low].from < to)
			cut = marks[low].from;
		if (cut > from) {
			error = editing_paint_text(page, list, tree, node, from, cut, underline, &piece);
			if (error != 0)
				return error;
			if (piece)
				*drawn = 1;
		}
		if (cut == to)
			break;
		if (marks[low].to > from)
			from = marks[low].to;
		low++;
	}

	/* Succeeded: the rest of the node is highlighted. */
	return 0;
}

/*
 * Tells whether a text of a style can be selected: not one user-select keeps
 * out, unless it is edited.
 */
int
page_selection_allows(
	const struct css_style *style,
	const struct dom_node *node)
{
	const struct dom_element *host;

	/* What is edited is selected whatever its property says. */
	if (style->user_select != CSS_USER_SELECT_NONE)
		return 1;
	host = page_editing_host_of_node(node);
	if (host == NULL)
		return 0;

	/* Succeeded: it is edited. */
	return 1;
}

/* Tells whether a ::selection rule painted a text node in the tree's last table (its texts are in the order of their addresses). */
static int
editing_selection_styled(
	const struct layout_tree *tree,
	const struct dom_node *node)
{
	const struct dom_node *const *texts;
	size_t low;
	size_t high;
	size_t middle;

	texts = tree->selection_texts.items;
	low = 0;
	high = tree->selection_texts.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if ((uintptr_t)texts[middle] < (uintptr_t)node)
			low = middle + 1U;
		else
			high = middle;
	}
	if (low >= tree->selection_texts.count || texts[low] != node)
		return 0;

	/* Succeeded: it was. */
	return 1;
}

/* Highlights a part of a text node, one rectangle a line, or draws a line a pixel high at its foot, cut as its box is, when it is seen; *drawn says it was. */
static int
editing_paint_text(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_node *node,
	size_t from,
	size_t to,
	int underline,
	int *drawn)
{
	struct layout_rect local[EDITING_LINES];
	struct layout_rect *rects;
	const struct layout_box *box;
	struct layout_finder find;
	struct paint_around around;
	size_t capacity;
	size_t count;
	size_t index;
	size_t first;
	size_t first_line;
	size_t end_line;
	uint32_t pin;
	int allowed;
	int styled;
	int seen;
	int error;

	/* A text that has a box that is seen. */
	*drawn = 0;
	editing_finder(page, tree, &find);
	box = find.lookup(find.context, node);
	if (box == NULL)
		return 0;
	seen = page_box_seen(box);
	if (!seen)
		return 0;

	/* Text the page keeps from being selected is not highlighted. */
	allowed = page_selection_allows(box->style, node);
	if (!allowed)
		return 0;

	/* Text a ::selection rule paints takes the rule's colors alone. */
	if (!underline) {
		styled = editing_selection_styled(tree, node);
		if (styled) {
			*drawn = 1;
			return 0;
		}
	}

	/* In the page's own layout only the lines that hold the text are looked at; a frame's tree has no such index. */
	first_line = 0;
	end_line = SIZE_MAX;
	if (tree == &page->layout)
		page_text_lines(page, node, &first_line, &end_line);

	/* The lines it covers, the room doubled until they all fit. */
	rects = local;
	capacity = EDITING_LINES;
	count = layout_text_rects_in(tree, &find, node, from, to, rects, capacity, first_line, end_line);
	while (count == capacity && capacity < EDITING_LINES_MAX) {
		if (rects != local)
			free(rects);
		capacity *= 2U;
		rects = malloc(capacity * sizeof(*rects));
		if (rects == NULL)
			return ENOMEM;
		count = layout_text_rects_in(tree, &find, node, from, to, rects, capacity, first_line, end_line);
	}

	/* The rectangles, moving as the box does. */
	error = 0;
	if (count != 0) {
		*drawn = 1;
		error = paint_around_begin(list, tree, box, 1, &around);
	}
	if (count != 0 && error == 0) {
		first = list->items.count;
		for (index = 0; index < count && error == 0; index++) {
			if (underline)
				error = paint_add_rect(list, rects[index].x, rects[index].y + rects[index].height - LAYOUT_UNIT, rects[index].width, LAYOUT_UNIT, box->style->color);
			else
				error = paint_add_rect(list, rects[index].x, rects[index].y, rects[index].width, rects[index].height, PAGE_SELECTION_COLOR);
		}
		pin = layout_pin_of(tree, box);
		paint_pin_items(list, first, pin);
		if (error == 0)
			error = paint_around_end(list, &around, pin);
	}
	if (rects != local)
		free(rects);
	if (error != 0)
		return error;

	/* Succeeded: the part is highlighted. */
	return 0;
}

/* Tells whether a node is an element a selection highlights as a whole: an img, a video or an input of type image. */
static int
editing_is_picture(
	const struct dom_node *node)
{
	const struct dom_element *element;
	int matches;
	int type;

	/* An img or a video. */
	matches = dom_element_is(node, DOM_NS_HTML, DOM_TAG_IMG);
	if (!matches)
		matches = dom_element_is(node, DOM_NS_HTML, DOM_TAG_VIDEO);
	if (matches)
		return 1;

	/* An input that shows a picture. */
	matches = dom_element_is(node, DOM_NS_HTML, DOM_TAG_INPUT);
	if (!matches)
		return 0;
	element = (const struct dom_element *)node;
	type = dom_input_type(element);
	if (type != DOM_INPUT_IMAGE)
		return 0;

	/* Succeeded: it is one. */
	return 1;
}

/* Puts the selection's color over the box of a picture, its borders too, when it is seen; *drawn says it was. */
static int
editing_paint_picture(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_node *node,
	int *drawn)
{
	const struct layout_box *box;
	struct layout_finder find;
	struct layout_rect rect;
	struct paint_around around;
	size_t first;
	uint32_t pin;
	int allowed;
	int found;
	int seen;
	int error;

	/* A picture that has a box that is seen, and is not a broken one's. */
	*drawn = 0;
	editing_finder(page, tree, &find);
	box = find.lookup(find.context, node);
	if (box == NULL || box->broken != 0)
		return 0;
	seen = page_box_seen(box);
	if (!seen)
		return 0;

	/* One the page keeps from being selected is not highlighted. */
	allowed = page_selection_allows(box->style, node);
	if (!allowed)
		return 0;

	/* Where it is. */
	found = layout_node_bounds_from(tree, box, node, &rect);
	if (!found || rect.width <= 0 || rect.height <= 0)
		return 0;

	/* The color over it, moving as the box does; the box's own clip, which its picture has, does not cut it. */
	error = paint_around_begin(list, tree, box, 0, &around);
	if (error != 0)
		return error;
	first = list->items.count;
	error = paint_add_rect(list, rect.x, rect.y, rect.width, rect.height, PAGE_SELECTION_COLOR);
	if (error != 0)
		return error;
	pin = layout_pin_of(tree, box);
	paint_pin_items(list, first, pin);
	error = paint_around_end(list, &around, pin);
	if (error != 0)
		return error;

	/* Succeeded: the picture is highlighted. */
	*drawn = 1;
	return 0;
}

/* Carries out the composition of a text in a host, between the key's events (page_editing_compose). */
static int
editing_compose(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *composed,
	size_t begin,
	size_t cursor)
{
	struct wb_units selected;
	int first;
	int takes;
	int error;

	/* A listener of the keydown may have taken the focus or the editing away. */
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* Nothing composed and nothing to compose. */
	first = !page->editing.composing;
	if (composed->length == 0 && first)
		return 0;

	/* The first text starts a composition; from now on the page is owed its end. */
	if (first) {
		/* compositionstart tells what the composition is to replace. */
		wb_units_init(&selected);
		error = editing_selected(page, host, &selected);
		if (error != 0) {
			wb_units_release(&selected);
			return error;
		}
		page->editing.composing = 1;
		page->editing.host = host;
		wb_units_clear(&page->editing.composed);
		error = bind_fire_composition_event(page_input_window(page, &host->node), &host->node, "compositionstart", selected.data, selected.length);
		wb_units_release(&selected);
		if (error != 0)
			return error;
		takes = editing_takes(page, host);
		if (!takes || !page->editing.composing)
			return 0;
	}

	/* The text composed now, and where its cursor is; what was composed is selected while it is replaced, as the browsers have it. */
	page->editing.cursor_begin = begin;
	page->editing.cursor = cursor;
	error = 0;
	if (!first)
		error = editing_select(page, host);
	if (error == 0)
		error = editing_told(page, host, composed);
	if (error != 0)
		return error;
	takes = editing_takes(page, host);
	if (!takes || !page->editing.composing)
		return 0;

	/* It goes into the DOM. */
	error = editing_update(page, host, composed, first, begin, cursor);
	if (error != 0)
		return error;

	/* No text ends the composing. */
	if (composed->length == 0) {
		error = page_editing_end(page, PAGE_EDITING_OVER);
		if (error != 0)
			return error;
	}

	/* Succeeded: the page heard of the composition. */
	return 0;
}

/*
 * Puts composed text into a host's DOM in place of what was composed (first:
 * of what is selected): beforeinput, the DOM, textInput for no text, which
 * takes it out, and input.  Nothing is told where the selection is not the
 * host's.
 */
static int
editing_update(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *composed,
	int first,
	size_t begin,
	size_t cursor)
{
	struct bind_window *window;
	struct vm_cell *range;
	const uint16_t *data;
	int canceled;
	int found;
	int changed;
	int takes;
	int error;

	/* The range replaced, kept alive across the listeners. */
	window = page_input_window(page, &host->node);
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	error = bind_editing_composing_target(window, &host->node, first, &range);

	/* beforeinput, which a composition cannot cancel. */
	found = range != NULL;
	if (error == 0 && found)
		error = editing_before(page, host, BIND_EDIT_INSERT, composed, 1, range, &canceled);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;
	if (!found)
		return 0;
	takes = editing_takes(page, host);
	if (!takes || !page->editing.composing)
		return 0;

	/* The DOM, with the cursor. */
	data = composed->data;
	if (composed->length == 0)
		data = editing_empty;
	error = bind_editing_compose(window, &host->node, data, composed->length, begin, cursor, 0, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;

	/* A text taken out is offered as an empty one, and input carries none then. */
	if (composed->length == 0) {
		error = editing_offer(page, host, composed, &canceled);
		if (error != 0)
			return error;
		takes = editing_takes(page, host);
		if (!takes || !page->editing.composing)
			return 0;
		data = NULL;
	}
	error = editing_input(page, host, BIND_EDIT_INSERT, data, composed->length, 1);
	if (error != 0)
		return error;
	editing_reveal(page);

	/* Succeeded: the DOM holds the composed text. */
	return 0;
}

/* Selects what an input method composes in a host, which is about to be replaced. */
static int
editing_select(
	struct page *page,
	struct dom_element *host)
{
	struct vm_cell *range;
	int error;

	/* The range given is not needed here. */
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	error = bind_editing_composing_target(page_input_window(page, &host->node), &host->node, 0, &range);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;

	/* Succeeded: the composed text is selected. */
	return 0;
}

/* Gives a byte offset of an input method's text in UTF-16 units, of at most length: the end when it is hidden or past the text. */
static int
editing_offset(
	const char *text,
	int bytes,
	size_t length,
	size_t *units)
{
	struct wb_units before;
	size_t size;
	int error;

	/* The end. */
	*units = length;
	size = strlen(text);
	if (bytes < 0 || (size_t)bytes > size)
		return 0;

	/* As many units as the bytes before it make. */
	wb_units_init(&before);
	error = wb_utf8_to_units((const unsigned char *)text, (size_t)bytes, &before);
	if (error == 0 && before.length < length)
		*units = before.length;
	wb_units_release(&before);
	if (error != 0)
		return error;

	/* Succeeded: the offset in units. */
	return 0;
}

/* Carries out an input method's deletion around the caret of a host (page_editing_delete). */
static int
editing_remove(
	struct page *page,
	struct dom_element *host,
	uint32_t before,
	uint32_t after)
{
	struct bind_window *window;
	struct vm_cell *range;
	int edit;
	int composing;
	int canceled;
	int found;
	int changed;
	int takes;
	int error;

	/* What it reaches, kept alive across the listeners. */
	window = page_input_window(page, &host->node);
	composing = page->editing.composing;
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	error = bind_editing_around(window, &host->node, before, after, composing, &range);

	/* beforeinput: of what follows the caret when only that is asked for. */
	edit = BIND_EDIT_BACKWARD;
	if (before == 0U && after != 0U)
		edit = BIND_EDIT_FORWARD;
	found = range != NULL;
	canceled = 0;
	if (error == 0 && found)
		error = editing_before(page, host, edit, NULL, composing, range, &canceled);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;
	if (!found || canceled)
		return 0;
	takes = editing_takes(page, host);
	if (!takes || composing != page->editing.composing)
		return 0;

	/* The DOM and input. */
	error = bind_editing_remove_around(window, &host->node, before, after, composing, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;
	error = editing_input(page, host, edit, NULL, 0, composing);
	if (error != 0)
		return error;

	/* Succeeded: the text around the caret is out. */
	return 0;
}

/* Carries out the commit of a text to a host, between the key's events (page_editing_commit). */
static int
editing_commit(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *committed)
{
	int composing;
	int stopped;
	int takes;
	int error;

	/* A listener of the keydown may have taken the focus or the editing away. */
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* The last text of a composition is told as composed, unchanged or not, as in Chromium. */
	composing = page->editing.composing;
	if (composing) {
		error = editing_select(page, host);
		if (error == 0)
			error = editing_told(page, host, committed);
		if (error != 0)
			return error;
		takes = editing_takes(page, host);
		if (!takes || !page->editing.composing)
			return 0;
	}

	/* The text goes in: beforeinput, textInput, the DOM and input; a listener of beforeinput may stop it all. */
	error = editing_insert(page, host, committed, composing, &stopped);
	if (error != 0)
		return error;
	if (stopped)
		return 0;

	/* The composition is over (nothing when it already is, or none was). */
	error = page_editing_end(page, PAGE_EDITING_OVER);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/* Tells the page the text an input method composes in a host now, which compositionend tells again. */
static int
editing_told(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text)
{
	struct bind_window *window;
	int skipped;
	int error;

	/* The text is kept. */
	wb_units_clear(&page->editing.composed);
	error = wb_units_append(&page->editing.composed, text->data, text->length);
	if (error != 0)
		return error;

	/* The event, when somebody hears it. */
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "compositionupdate");
	if (skipped)
		return 0;
	error = bind_fire_composition_event(window, &host->node, "compositionupdate", text->data, text->length);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/*
 * Commits an input method's text into a host: beforeinput (which a text
 * outside a composition can cancel), textInput, the DOM and input, while the
 * host still takes it.  A page hears beforeinput and textInput even where the
 * selection is not the host's; the DOM takes nothing then.  *stopped says
 * that a listener of beforeinput took the host or the composition away, which
 * ends the commit there.
 */
static int
editing_insert(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text,
	int composing,
	int *stopped)
{
	struct vm_cell *range;
	int canceled;
	int takes;
	int error;

	/* The range the text would replace, kept alive across the listeners. */
	*stopped = 0;
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	if (composing)
		error = bind_editing_composing_target(page_input_window(page, &host->node), &host->node, 0, &range);
	else
		error = editing_target(page, host, BIND_EDIT_INSERT, &range);

	/* beforeinput. */
	canceled = 0;
	if (error == 0)
		error = editing_before(page, host, BIND_EDIT_INSERT, text, composing, range, &canceled);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;
	takes = editing_takes(page, host);
	if (!takes || (composing && !page->editing.composing)) {
		*stopped = 1;
		return 0;
	}

	/* textInput, unless the edit was canceled. */
	if (!canceled) {
		error = editing_offer(page, host, text, &canceled);
		if (error != 0)
			return error;
	}

	/* The DOM and input, while the host still takes the text. */
	takes = editing_takes(page, host);
	if (canceled || !takes || (composing && !page->editing.composing))
		return 0;
	error = editing_commit_text(page, host, text, composing);
	if (error != 0)
		return error;

	/* Succeeded: the text is in, or the page refused it. */
	return 0;
}

/*
 * Carries out an edit a key or a paste makes in a host (a text typed or pasted,
 * a deletion, or a paragraph or line break): beforeinput, textInput for a text
 * or a break, the DOM and input.  Nothing is told where the selection is not
 * the host's.
 */
static int
editing_type(
	struct page *page,
	struct dom_element *host,
	int edit,
	const struct wb_units *text,
	const struct wb_units *html)
{
	const struct wb_units *offered;
	struct wb_units none;
	struct vm_cell *range;
	int canceled;
	int takes;
	int error;

	/* The range the edit reaches, kept alive across the listeners. */
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	error = editing_target(page, host, edit, &range);

	/* beforeinput, when the selection is the host's. */
	canceled = 1;
	if (error == 0 && range != NULL)
		error = editing_before(page, host, edit, text, 0, range, &canceled);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;

	/* A canceled edit, or one with no selection of the host's, changes nothing. */
	if (canceled)
		return 0;
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* textInput, which offers a text about to go in (the "\n" of a paragraph or line break). */
	if (edit == BIND_EDIT_INSERT || edit == BIND_EDIT_PARAGRAPH || edit == BIND_EDIT_LINE_BREAK || editing_pastes(edit)) {
		/* A paste into rich text offers no text, so that no listener takes it for typing. */
		offered = text;
		if (editing_pastes(edit)) {
			wb_units_init(&none);
			offered = editing_data(host, edit, text);
			if (offered == NULL)
				offered = &none;
		}

		/* The offer, which a listener may refuse. */
		error = editing_offer(page, host, offered, &canceled);
		if (error != 0)
			return error;
		if (canceled)
			return 0;
		takes = editing_takes(page, host);
		if (!takes)
			return 0;
	}

	/* The DOM and input. */
	error = editing_change(page, host, edit, text, html, 0);
	if (error != 0)
		return error;

	/* Succeeded: the edit is made, or there was nothing to take. */
	return 0;
}

/* Asks for the StaticRange an edit would reach in a host; *range is left NULL where the selection is not the host's. */
static int
editing_target(
	struct page *page,
	struct dom_element *host,
	int edit,
	struct vm_cell **range)
{
	int error;

	/* The range, which the page's own layout may be asked for. */
	error = bind_editing_target(page_input_window(page, &host->node), &host->node, editing_dom_edit(edit), range);
	if (error != 0)
		return error;

	/* Succeeded: the range, if there is one. */
	return 0;
}

/* Fires the beforeinput of an edit at a host; *canceled says that a listener canceled it (one of a composition cannot be). */
static int
editing_before(
	struct page *page,
	struct dom_element *host,
	int edit,
	const struct wb_units *text,
	int composing,
	struct vm_cell *range,
	int *canceled)
{
	const struct wb_units *told;
	struct bind_input input;
	struct bind_window *window;
	int skipped;
	int plain;
	int error;

	/* Nobody to hear it is nobody to cancel it. */
	*canceled = 0;
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "beforeinput");
	if (skipped)
		return 0;

	/* The edit, the text it tells of, and the range it reaches. */
	memset(&input, 0, sizeof(input));
	input.type = "beforeinput";
	input.input_type = editing_input_type(edit, composing);
	told = editing_data(host, edit, text);
	if (told != NULL) {
		input.data = told->data;
		input.length = told->length;
		if (told->length == 0)
			input.data = editing_empty;
	}
	input.composing = composing;
	input.cancelable = !composing;
	if (editing_pastes(edit))
		input.transfer = page->paste_transfer;

	/* A host of plain text is told no range, as the browsers report it. */
	plain = dom_element_editing_plain(host);
	if (!plain)
		input.target_range = range;

	/* The event. */
	error = bind_fire_input_event(window, &host->node, &input, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the edit to come. */
	return 0;
}

/* Offers a text about to go into a host (textInput); *canceled says that a listener refused it. */
static int
editing_offer(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text,
	int *canceled)
{
	struct bind_window *window;
	const uint16_t *data;
	int skipped;
	int error;

	/* Nobody to hear it is nobody to refuse it. */
	*canceled = 0;
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "textInput");
	if (skipped)
		return 0;

	/* The event. */
	data = text->data;
	if (text->length == 0)
		data = editing_empty;
	error = bind_fire_text_event(window, &host->node, data, text->length, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/* Makes an edit in a host's DOM and tells the page of it (input) when anything changed. */
static int
editing_change(
	struct page *page,
	struct dom_element *host,
	int edit,
	const struct wb_units *text,
	const struct wb_units *html,
	int composing)
{
	const struct wb_units *told;
	struct bind_window *window;
	const uint16_t *data;
	size_t length;
	int markup;
	int changed;
	int error;

	/* The text of an insert or a paste (a paste of no text is still a string to the DOM's side). */
	data = NULL;
	length = 0;
	if (edit == BIND_EDIT_INSERT || editing_pastes(edit)) {
		data = text->data;
		length = text->length;
		if (editing_pastes(edit) && length == 0)
			data = editing_empty;
	}

	/*
	 * The DOM's side of it: the HTML of a paste first, and its text when nothing of the HTML goes in.  HTML with no
	 * text beside it replaces what is selected even when nothing of it would be seen.
	 */
	window = page_input_window(page, &host->node);
	changed = 0;
	if (html != NULL) {
		markup = BIND_EDIT_PASTE_HTML;
		if (length == 0U)
			markup = BIND_EDIT_PASTE_HTML_ALONE;
		error = bind_editing_apply(window, &host->node, markup, html->data, html->length, &changed);
		if (error != 0)
			return error;
	}
	if (!changed && (html == NULL || length != 0U))
		error = bind_editing_apply(window, &host->node, editing_dom_edit(edit), data, length, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;

	/* input, with the text it tells of, which is not always the text that went in. */
	data = NULL;
	length = 0;
	told = editing_data(host, edit, text);
	if (told != NULL) {
		data = told->data;
		length = told->length;
	}

	/* The event. */
	error = editing_input(page, host, edit, data, length, composing);
	if (error != 0)
		return error;
	editing_reveal(page);

	/* Succeeded: the page heard of the change. */
	return 0;
}

/* Puts a committed text into a host's DOM: in place of what was composed, or of what is selected. */
static int
editing_commit_text(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text,
	int composing)
{
	const uint16_t *data;
	int changed;
	int error;

	/* Outside a composition it goes in as typed. */
	if (!composing) {
		error = editing_change(page, host, BIND_EDIT_INSERT, text, NULL, 0);
		return error;
	}

	/* The composed text becomes it, the caret after it. */
	data = text->data;
	if (text->length == 0)
		data = editing_empty;
	error = bind_editing_compose(page_input_window(page, &host->node), &host->node, data, text->length, text->length, text->length, 1, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;

	/* input. */
	error = editing_input(page, host, BIND_EDIT_INSERT, data, text->length, 1);
	if (error != 0)
		return error;
	editing_reveal(page);

	/* Succeeded: the page heard of the change. */
	return 0;
}

/* Tells the page of an edit made (input, which cannot be canceled); with nobody to hear it, the jobs the change left are run here. */
static int
editing_input(
	struct page *page,
	struct dom_element *host,
	int edit,
	const uint16_t *data,
	size_t length,
	int composing)
{
	struct bind_input input;
	struct bind_window *window;
	int canceled;
	int skipped;
	int error;

	/* Nobody to hear it. */
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "input");
	if (skipped) {
		error = bind_checkpoint(window);
		if (error != 0)
			return error;
		return 0;
	}

	/* The event. */
	memset(&input, 0, sizeof(input));
	input.type = "input";
	input.input_type = editing_input_type(edit, composing);
	input.data = data;
	input.length = length;
	input.composing = composing;
	if (editing_pastes(edit))
		input.transfer = page->paste_transfer;
	error = bind_fire_input_event(window, &host->node, &input, &canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the edit. */
	return 0;
}

/*
 * Gives the move of the selection a key makes (a BIND_CARET_*), or -1 for none.  As in a text control, with Control the
 * arrows to the sides go by words, and Home and End to the host's ends.  Control also takes the arrows up and down by
 * paragraphs; Page Up and Page Down with it are not the host's.
 */
static int
editing_move_of(
	const char *key,
	int control)
{
	static const char *const keys[] = { "ArrowLeft", "ArrowRight", "Home", "End", "ArrowUp", "ArrowDown", "PageUp", "PageDown" };
	static const int moves[] = { BIND_CARET_LEFT, BIND_CARET_RIGHT, BIND_CARET_HOME, BIND_CARET_END, BIND_CARET_UP, BIND_CARET_DOWN,
	    BIND_CARET_PAGE_UP, BIND_CARET_PAGE_DOWN };
	static const int controlled[] = { BIND_CARET_WORD_LEFT, BIND_CARET_WORD_RIGHT, BIND_CARET_START, BIND_CARET_FINISH,
	    BIND_CARET_PARAGRAPH_UP, BIND_CARET_PARAGRAPH_DOWN, -1, -1 };
	size_t index;
	int differs;

	/* The table's names. */
	for (index = 0; index < sizeof(keys) / sizeof(keys[0]); index++) {
		differs = strcmp(key, keys[index]);
		if (differs == 0)
			return control ? controlled[index] : moves[index];
	}

	/* A key that moves nothing. */
	return -1;
}

/*
 * Scrolls the focused editing host's caret into view after an edit or a move, the host being looked up again as the
 * page's listeners may have taken it away.
 */
static void
editing_reveal(
	struct page *page)
{
	struct dom_element *host;

	/* The host that has the focus now. */
	host = page_editing_host(page);
	if (host == NULL)
		return;

	/* Its document's selection is what is shown. */
	bind_scroll_caret_into_view(page_input_window(page, &host->node));
}

/* Gives the inputType of an edit of a host. */
static const char *
editing_input_type(
	int edit,
	int composing)
{
	/* A deletion by its direction or cut. */
	if (edit == BIND_EDIT_BACKWARD)
		return "deleteContentBackward";
	if (edit == BIND_EDIT_FORWARD)
		return "deleteContentForward";
	if (edit == BIND_EDIT_WORD_BACKWARD)
		return "deleteWordBackward";
	if (edit == BIND_EDIT_WORD_FORWARD)
		return "deleteWordForward";
	if (edit == BIND_EDIT_CUT)
		return "deleteByCut";

	/* A break of the paragraph or of the line. */
	if (edit == BIND_EDIT_PARAGRAPH)
		return "insertParagraph";
	if (edit == BIND_EDIT_LINE_BREAK)
		return "insertLineBreak";

	/* A paste, a drop and the deletion of a move by dragging. */
	if (edit == BIND_EDIT_PASTE)
		return "insertFromPaste";
	if (edit == BIND_EDIT_DROP)
		return "insertFromDrop";
	if (edit == BIND_EDIT_DRAG)
		return "deleteByDrag";

	/* The formatting of what is selected. */
	if (edit == BIND_EDIT_BOLD)
		return "formatBold";
	if (edit == BIND_EDIT_ITALIC)
		return "formatItalic";
	if (edit == BIND_EDIT_UNDERLINE)
		return "formatUnderline";
	if (edit == BIND_EDIT_STRIKE)
		return "formatStrikeThrough";

	/* insertHTML reports an empty inputType. */
	if (edit == BIND_EDIT_INSERT_HTML)
		return "";

	/* A text, typed or composed. */
	if (composing)
		return "insertCompositionText";
	return "insertText";
}

/*
 * Gives the text an edit's beforeinput and input carry as data: the text typed,
 * or what is pasted into a host of plain text; NULL for none (a paste into rich
 * text tells none).
 */
static const struct wb_units *
editing_data(
	const struct dom_element *host,
	int edit,
	const struct wb_units *text)
{
	int plain;

	/* A text typed tells itself. */
	if (edit == BIND_EDIT_INSERT)
		return text;

	/* A deletion or a break tells none. */
	if (!editing_pastes(edit))
		return NULL;

	/* A paste or a drop tells its text to a host of plain text only. */
	plain = dom_element_editing_plain(host);
	if (!plain)
		return NULL;

	/* The text pasted. */
	return text;
}

/* Gives the edit the prelude's DOM makes for one of the engine's: a drop goes in as a paste, a drag's deletion is a cut. */
static int
editing_dom_edit(
	int edit)
{
	/* The two the events name apart. */
	if (edit == BIND_EDIT_DROP)
		return BIND_EDIT_PASTE;
	if (edit == BIND_EDIT_DRAG)
		return BIND_EDIT_CUT;

	/* Any other is its own. */
	return edit;
}

/* Tells whether an edit puts copied or dragged forms in. */
static int
editing_pastes(
	int edit)
{
	/* A paste or a drop. */
	return edit == BIND_EDIT_PASTE || edit == BIND_EDIT_DROP;
}

/* Finds a node's first box in a layout tree for the caret (a layout_box_lookup whose context is the tree). */
static const struct layout_box *
editing_box_lookup(
	void *context,
	const struct dom_node *node)
{
	const struct layout_box *box;

	/* The tree's first box of the node. */
	box = layout_box_of(context, node);

	/* The box, or none. */
	return box;
}

/* Finds a node's first box in the page's own layout through its index (a layout_box_lookup whose context is the page). */
static const struct layout_box *
editing_page_lookup(
	void *context,
	const struct dom_node *node)
{
	const struct layout_box *box;

	/* The page's index. */
	box = page_first_box(context, node);

	/* The box, or none. */
	return box;
}

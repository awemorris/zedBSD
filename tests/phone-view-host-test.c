/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of Phone's view: editing a contact, the question before
 * removing one, starting a conversation from a number typed into the
 * search, driven with keys as the window drives it, and the order of the
 * list as messages come.
 *
 *   test FOLDER FONT FALLBACK
 */

#include "userland/desktop/phone/phone.h"
#include "userland/desktop/preview/client.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIDTH	900
#define HEIGHT	600

static int failures;
static int checks;
static struct ph_view view;
static struct kl_ui *ui;
static struct kl_style style;
static struct kl_canvas canvas;
static struct kl_text text;
static uint64_t now_us = 1000000U;

/* Counts one check and reports it when it fails. */
static void
check(
	int ok,
	const char *what)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* The program's log. */
void
ph_log(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf("\n");
}

/* The appearance the widgets ask: light. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return 0U;
}

/* No preview is made in a host test. */
int
preview_picture_begin(
	const char *input,
	const struct preview_request *request,
	struct preview_pending *pending)
{
	(void)input;
	(void)request;
	(void)pending;
	return ENOTSUP;
}

/* No preview comes. */
int
preview_picture_follow(
	struct preview_pending *pending,
	struct preview_picture *picture,
	int *error)
{
	(void)pending;
	(void)picture;
	(void)error;
	return 0;
}

/* No preview to give up. */
void
preview_picture_cancel(
	struct preview_pending *pending)
{
	(void)pending;
}

/* The previews the view draws: none here. */
int
ph_preview(
	const char *path,
	int side,
	int cover,
	struct kl_image *image)
{
	(void)path;
	(void)side;
	(void)cover;
	(void)image;
	return ENOENT;
}

/* No picture to adopt. */
void
ph_preview_adopt(
	struct preview_picture *picture,
	struct kl_image *image)
{
	(void)picture;
	(void)image;
}

/* No unsent files. */
size_t
ph_draft_count(
	const struct ph_view *shown,
	const char *contact)
{
	(void)shown;
	(void)contact;
	return 0U;
}

/* No unsent file to remove. */
void
ph_draft_remove(
	struct ph_view *shown,
	size_t index)
{
	(void)shown;
	(void)index;
}

/* No unsent file to release. */
void
ph_draft_release(
	struct ph_view *shown)
{
	(void)shown;
}

/* Draws a frame and gives the view the keys no widget took, as the window does. */
static void
frame(
	void)
{
	struct kl_event event;
	int taken;

	now_us += 16000U;
	kl_ui_begin(ui, now_us);
	ph_view_draw(&view, ui, &style, WIDTH, HEIGHT, now_us);
	(void)kl_ui_end(ui, now_us);
	for (;;) {
		taken = kl_ui_take(ui, &event);
		if (!taken)
			break;
		if (event.kind == KL_EVENT_KEY)
			ph_view_key(&view, event.code, event.modifiers, now_us);
	}
}

/* Presses one key and draws it. */
static void
key(
	uint32_t code,
	unsigned modifiers)
{
	(void)kl_ui_key(ui, code, 1, modifiers);
	(void)kl_ui_key(ui, code, 0, modifiers);
	frame();
	frame();
}

/* Takes every request, telling whether one of the action was among them. */
static int
requested(
	unsigned action,
	long *contact)
{
	struct ph_request request;
	int found;
	int taken;

	found = 0;
	for (;;) {
		taken = ph_view_take_request(&view, &request);
		if (!taken)
			break;
		if (request.action == action && !found) {
			found = 1;
			if (contact != NULL)
				*contact = request.contact;
		}
	}
	return found;
}

/* The row with this name, or -1. */
static long
row_named(
	const char *name)
{
	const struct ph_contact *contacts;
	size_t count;
	size_t index;

	contacts = ph_contacts(&count);
	for (index = 0; index < count; index++) {
		if (strcmp(contacts[index].name, name) == 0)
			return (long)index;
	}
	return -1;
}

/* Shows a row and forgets what that asked of the window. */
static void
show(
	long index)
{
	ph_view_select(&view, index);
	(void)requested(PH_ACTION_READ, NULL);
	frame();
}

/* The form of editing, filled from the contact shown. */
static void
check_edit(
	void)
{
	show(row_named("Alice"));
	check(ph_view_action_state(&view, PH_ACTION_EDIT) == 0U, "a contact can be edited");
	check(ph_view_action_state(&view, PH_ACTION_DELETE) == 0U, "a contact can be removed");
	ph_view_action(&view, PH_ACTION_EDIT, now_us);
	check(view.adding == 1 && view.editing == 1, "the form edits the contact");
	check(strcmp(view.new_name.text, "Alice") == 0 && strcmp(view.new_number.text, "090-1111-2222") == 0, "the form is filled");
	frame();
	ph_view_action(&view, PH_ACTION_SAVE, now_us);
	check(requested(PH_ACTION_SAVE, NULL), "the window is asked to save");
	ph_view_action(&view, PH_ACTION_CANCEL, now_us);
	check(view.adding == 0 && view.editing == 0, "cancel leaves the form");
	ph_view_action(&view, PH_ACTION_ADD, now_us);
	check(view.adding == 1 && view.editing == 0 && view.new_name.length == 0U, "a new contact's form is empty");
	ph_view_action(&view, PH_ACTION_CANCEL, now_us);
}

/* The question before removing: the keyboard starts on Cancel. */
static void
check_delete(
	void)
{
	long alice;
	long asked;

	alice = row_named("Alice");
	show(alice);

	/* Enter at once cancels; the list does not move under the question. */
	ph_view_action(&view, PH_ACTION_DELETE, now_us);
	frame();
	check(view.delete_id != NULL, "the question shows");
	key(KL_KEY_UP, 0U);
	key(KL_KEY_DOWN, 0U);
	check(view.selected == alice && view.delete_id != NULL, "the list does not move under the question");
	key(KL_KEY_ENTER, 0U);
	check(view.delete_id == NULL, "Enter answers");
	check(!requested(PH_ACTION_DELETE, NULL), "and it is Cancel");

	/* Esc cancels. */
	ph_view_action(&view, PH_ACTION_DELETE, now_us);
	frame();
	key(KL_KEY_ESC, 0U);
	check(view.delete_id == NULL && !requested(PH_ACTION_DELETE, NULL), "Esc cancels");

	/* Shift+Tab to Delete, then Enter, asks the window. */
	ph_view_action(&view, PH_ACTION_DELETE, now_us);
	frame();
	key(KL_KEY_TAB, KL_MOD_SHIFT);
	key(KL_KEY_ENTER, 0U);
	asked = -1;
	check(view.delete_id == NULL && requested(PH_ACTION_DELETE, &asked) && asked == alice, "Delete asks the window");
}

/* A number's conversation: not removed; editing it makes a contact. */
static void
check_conversation(
	void)
{
	show(row_named("070-7777-8888"));
	check(ph_view_action_state(&view, PH_ACTION_DELETE) == KL_ACTION_DISABLED, "a conversation is not removed");
	ph_view_action(&view, PH_ACTION_DELETE, now_us);
	check(view.delete_id == NULL, "no question for a conversation");
	ph_view_action(&view, PH_ACTION_EDIT, now_us);
	check(view.adding == 1 && view.editing == 0, "editing a conversation makes a contact");
	check(view.new_name.length == 0U && strcmp(view.new_number.text, "070-7777-8888") == 0, "with its number filled");
	ph_view_action(&view, PH_ACTION_CANCEL, now_us);
}

/* The unsent words follow a renamed contact, and a removed row takes them along. */
static void
check_waiting(
	void)
{
	const struct ph_contact *contacts;
	size_t count;
	size_t at;
	size_t held;
	long alice;
	long bob;
	char id[64];

	alice = row_named("Alice");
	bob = row_named("Bob");
	show(alice);
	kl_field_set(&view.message, "for alice");
	show(bob);
	contacts = ph_contacts(&count);
	(void)snprintf(id, sizeof(id), "%s", contacts[alice].id);
	ph_view_rename_contact(&view, id, "n819011112222");
	held = 0U;
	for (at = 0U; at < PH_WRITTEN_MAX; at++) {
		if (view.written[at].contact == NULL)
			continue;
		held++;
		check(strcmp(view.written[at].contact, "n819011112222") == 0, "the words follow the new ID");
	}
	check(held == 1U, "the words wait");
	ph_view_forget_contact(&view, "n819011112222", alice);
	for (at = 0U; at < PH_WRITTEN_MAX; at++)
		check(view.written[at].contact == NULL, "a removed row's words go");
	check(view.selected == (bob > alice ? bob - 1 : bob), "the row shown stays the same contact");
}

/* Types words into the search field and presses Enter. */
static void
search_and_enter(
	const char *words)
{
	view.search_focus = 1;
	frame();
	kl_field_set(&view.search, words);
	frame();
	key(KL_KEY_ENTER, 0U);
}

/* A number typed into the search starts a conversation; other words do not. */
static void
check_dial(
	void)
{
	const struct ph_contact *contacts;
	size_t before;
	size_t count;

	contacts = ph_contacts(&before);
	search_and_enter("12");
	contacts = ph_contacts(&count);
	check(count == before, "two digits start nothing");
	search_and_enter("03a123456");
	contacts = ph_contacts(&count);
	check(count == before, "letters start nothing");
	search_and_enter("+819011112222");
	contacts = ph_contacts(&count);
	check(count == before, "a number a contact has makes no new one");
	search_and_enter(" 03-1234-5678 ");
	contacts = ph_contacts(&count);
	check(count == before + 1U, "a new number starts a conversation");
	check(view.selected >= 0 && strcmp(contacts[view.selected].id, "n81312345678") == 0, "and shows it");
	check(view.selected >= 0 && strcmp(contacts[view.selected].number, "03-1234-5678") == 0, "with the number trimmed");
	check(view.search.length == 0U, "and empties the search");
	(void)requested(PH_ACTION_READ, NULL);
}

/* A new message puts its conversation first; the row shown stays the same one. */
static void
check_order(
	void)
{
	const struct ph_contact *contacts;
	size_t count;
	size_t item;
	long alice;
	long at;
	int moved;

	/* The latest first from the store's opening: Bob, Alice, then the conversations without a new message. */
	at = row_named("Alice");
	show(row_named("070-7777-8888"));
	check(ph_store_add_item(at, PH_TEXT, PH_SMS, 0, 9000, PH_STATE_READ, "new", NULL, &item) == 0, "a message comes");
	moved = ph_view_sort(&view);
	contacts = ph_contacts(&count);
	alice = row_named("Alice");
	check(alice == 0, "its conversation is first");
	check(view.selected >= 0 && strcmp(contacts[view.selected].name, "070-7777-8888") == 0, "the row shown is the same conversation");
	check(moved == 0, "the row shown, below the two first, stays where it is");

	/* The row shown is the one that moves. */
	show(row_named("070-7777-8888"));
	check(ph_store_add_item(view.selected, PH_TEXT, PH_SMS, 1, 9500, PH_STATE_SENT, "sent", NULL, &item) == 0, "a message is sent");
	moved = ph_view_sort(&view);
	check(moved == 1 && view.selected == 0, "the row shown goes first with it");
	check(ph_view_sort(&view) == 0, "a sorted list does not move");
}

/* The form stays on its contact while rows come, go and move. */
static void
check_edit_moving(
	void)
{
	const struct ph_contact *contacts;
	size_t count;
	size_t item;
	long carol;
	long at;

	/* A contact without messages, then the form on Alice. */
	check(ph_store_add_contact("Carol", "080-5555-0000", &carol) == 0, "another contact");
	show(row_named("Alice"));
	ph_view_action(&view, PH_ACTION_EDIT, now_us);
	check(ph_view_editing_row(&view) == row_named("Alice"), "the form is Alice's");

	/* A message moves a conversation up, and a row goes away. */
	check(ph_store_add_item(row_named("Bob"), PH_TEXT, PH_SMS, 0, 9900, PH_STATE_READ, "up", NULL, &item) == 0, "a message comes");
	(void)ph_view_sort(&view);
	check(ph_store_remove_contact(row_named("Carol")) == 0, "a row goes away");
	at = ph_view_editing_row(&view);
	check(at == row_named("Alice"), "the form is still Alice's");
	check(ph_store_change_contact(at, "Alice", "090-1111-2222") == 0, "saved on Alice");
	contacts = ph_contacts(&count);
	check(row_named("Bob") >= 0 && strcmp(contacts[row_named("Bob")].number, "080-3333-4444") == 0, "the others stay as they were");
	ph_view_action(&view, PH_ACTION_CANCEL, now_us);
}

/* The first contact the search's words show, by name, or NULL for none. */
static const char *
first_found(
	const char *words)
{
	const struct ph_contact *contacts;
	size_t count;

	kl_field_set(&view.search, words);
	view.selected = -1;
	ph_view_key(&view, KL_KEY_UP, 0U, now_us);
	(void)requested(PH_ACTION_READ, NULL);
	contacts = ph_contacts(&count);
	if (view.selected < 0 || (size_t)view.selected >= count)
		return NULL;
	return contacts[view.selected].name;
}

/* Reports whether the search's words show this contact first. */
static int
finds(
	const char *words,
	const char *name)
{
	const char *found;

	found = first_found(words);
	if (name == NULL)
		return found == NULL;
	return found != NULL && strcmp(found, name) == 0;
}

/* A number typed finds a contact however either of them is written. */
static void
check_search(
	void)
{
	long index;

	check(ph_store_add_contact("Dan", "+81-50-1234-0000", &index) == 0, "a contact with the country code");
	check(finds("09011112222", "Alice"), "digits without the hyphens");
	check(finds("1111 2222", "Alice"), "digits from the middle");
	check(finds("+81 90 1111", "Alice"), "typed with the country code");
	check(finds("0081 80 3333", "Bob"), "typed with 00 and the country code");
	check(finds("(070) 7777", "070-7777-8888"), "a number's conversation too");
	check(finds("050-1234", "Dan"), "typed as dialled, kept with the country code");
	check(finds("1111-9999", NULL), "other digits find nothing");
	check(finds("a1111", NULL), "words are not read as a number");
	check(finds("ali", "Alice"), "a name as before");
	kl_field_set(&view.search, "");
}

/* Reports whether a spot's link reads as these bytes. */
static int
spot_reads(
	const struct ph_spot *spot,
	const char *words)
{
	const struct ph_contact *contacts;
	size_t count;
	size_t at;
	size_t length;
	long contact;
	int error;

	error = ph_store_find_serial(spot->serial, &contact, &at);
	if (error != 0)
		return 0;
	contacts = ph_contacts(&count);
	length = strlen(words);
	if (spot->length != length)
		return 0;
	return memcmp(contacts[contact].items[at].text + spot->start, words, length) == 0;
}

/* The nth line of a link of the last frame, or NULL. */
static const struct ph_spot *
link_spot(
	size_t n)
{
	size_t index;

	for (index = 0U; index < view.spot_count; index++) {
		if (view.spots[index].length == 0U)
			continue;
		if (n == 0U)
			return &view.spots[index];
		n--;
	}
	return NULL;
}

/* Clicks the middle of a spot and reports the link the window is asked to open. */
static int
click_opens(
	const struct ph_spot *spot,
	const char *link)
{
	struct ph_request request;
	double x;
	double y;
	int found;
	int taken;

	x = (double)spot->rect.x + (double)spot->rect.width / 2.0;
	y = (double)spot->rect.y + (double)spot->rect.height / 2.0;
	now_us += 1000000U;
	(void)kl_ui_pointer_motion(ui, x, y);
	(void)kl_ui_pointer_button(ui, 1, now_us);
	(void)kl_ui_pointer_button(ui, 0, now_us);
	frame();
	found = 0;
	for (;;) {
		taken = ph_view_take_request(&view, &request);
		if (!taken)
			break;
		if (request.action == PH_ACTION_OPEN_LINK && strcmp(request.path, link) == 0)
			found++;
	}
	return found == 1;
}

/* Web links of a message are clicked and copied; a right press offers the message. */
static void
check_links(
	void)
{
	const struct ph_spot *first;
	const struct ph_spot *second;
	const struct ph_spot *line;
	char long_link[128];
	size_t item;
	size_t lines;
	size_t index;
	long dan;
	double x;
	double y;

	/* Two links between sentences' marks, and words that are no links. */
	dan = row_named("Dan");
	check(ph_store_add_item(dan, PH_TEXT, PH_SMS, 0, 100, PH_STATE_READ, "ftp://x.example http:// httpx://y", NULL, &item) == 0, "words without a link");
	show(dan);
	frame();
	check(link_spot(0U) == NULL, "no link in them");
	check(ph_store_add_item(dan, PH_TEXT, PH_SMS, 0, 200, PH_STATE_READ, "a https://e.example/a)\xe3\x80\x82 b http://f.example/x.", NULL, &item) == 0, "a message with links");
	show(dan);
	frame();
	first = link_spot(0U);
	second = link_spot(1U);
	check(first != NULL && spot_reads(first, "https://e.example/a"), "the first link without the marks");
	check(second != NULL && spot_reads(second, "http://f.example/x"), "the second link without the period");
	check(link_spot(2U) == NULL, "two links");
	if (first == NULL || second == NULL)
		return;

	/* The right button on the link, beside it, and off any message. */
	x = (double)first->rect.x + 2.0;
	y = (double)first->rect.y + 2.0;
	check(ph_view_context(&view, x, y) == 1, "a menu on the link");
	check(view.menu_link != NULL && strcmp(view.menu_link, "https://e.example/a") == 0, "with the link");
	check(view.menu_text != NULL && strncmp(view.menu_text, "a https://", 10U) == 0, "and the message");
	ph_view_action(&view, PH_ACTION_COPY_LINK, now_us);
	check(requested(PH_ACTION_COPY_LINK, NULL), "Copy Link asks the window");
	check(ph_view_context(&view, x - 8.0, y) == 1 && view.menu_link == NULL, "beside the link: the message only");
	ph_view_action(&view, PH_ACTION_COPY_LINK, now_us);
	check(!requested(PH_ACTION_COPY_LINK, NULL), "no link to copy there");
	ph_view_action(&view, PH_ACTION_COPY, now_us);
	check(requested(PH_ACTION_COPY, NULL), "Copy asks the window");
	check(ph_view_context(&view, 5.0, 5.0) == 0 && view.menu_text == NULL, "nothing off a message");
	check(click_opens(first, "https://e.example/a"), "a click opens the link");
	frame();
	second = link_spot(1U);
	check(second != NULL && click_opens(second, "http://f.example/x"), "and the other");

	/* Japanese text right after a link, a link's own brackets in the sentence's, and a scheme in capitals. */
	check(ph_store_add_item(dan, PH_TEXT, PH_SMS, 0, 250, PH_STATE_READ,
	    "\xe8\xa6\x8bhttps://g.example/b\xe3\x80\x82\xe7\xb6\x9a (https://h.example/c_(d)) HTTP://I.example/?q=%20z!", NULL, &item) == 0,
	    "a message with links between other marks");
	show(dan);
	frame();
	check(link_spot(2U) != NULL && spot_reads(link_spot(2U), "https://g.example/b"), "a link ends where Japanese text goes on");
	check(link_spot(3U) != NULL && spot_reads(link_spot(3U), "https://h.example/c_(d)"), "a link keeps the bracket it opened");
	check(link_spot(4U) != NULL && spot_reads(link_spot(4U), "HTTP://I.example/?q=%20z"), "a scheme in capitals");
	check(link_spot(5U) == NULL, "three more links");

	/* A link broken over lines is one link on each. */
	memcpy(long_link, "https://e.example/", 18U);
	memset(long_link + 18, 'a', 100U);
	long_link[118] = '\0';
	check(ph_store_add_item(dan, PH_TEXT, PH_SMS, 0, 300, PH_STATE_READ, long_link, NULL, &item) == 0, "a long link");
	show(dan);
	frame();
	lines = 0U;
	line = NULL;
	for (index = 0U; index < view.spot_count; index++) {
		if (view.spots[index].length != 118U)
			continue;
		lines++;
		line = &view.spots[index];
	}
	check(lines >= 2U, "its lines each take the press");
	check(line != NULL && spot_reads(line, long_link) && click_opens(line, long_link), "the last line opens the whole link");
}

/* Runs the checks. */
int
main(
	int argc,
	char **argv)
{
	char root[1024];
	uint32_t *pixels;
	long index;
	size_t item;
	int error;

	if (argc != 4) {
		fprintf(stderr, "usage: %s directory font fallback\n", argv[0]);
		return 2;
	}

	/* Two contacts and a number's conversation. */
	(void)snprintf(root, sizeof(root), "%s/view", argv[1]);
	ph_store_set_country("81");
	error = ph_store_open(root);
	if (error != 0)
		return 2;
	error = ph_store_add_contact("Alice", "090-1111-2222", &index);
	error |= ph_store_add_item(index, PH_TEXT, PH_SMS, 0, 2000, PH_STATE_READ, "hello", NULL, &item);
	error |= ph_store_add_contact("Bob", "080-3333-4444", &index);
	error |= ph_store_add_item(index, PH_TEXT, PH_SMS, 0, 3000, PH_STATE_READ, "hi", NULL, &item);
	index = ph_store_conversation("070-7777-8888", NULL, 1);
	error |= ph_store_add_item(index, PH_TEXT, PH_SMS, 0, 1000, PH_STATE_READ, "yo", NULL, &item);
	if (error != 0)
		return 2;

	/* The view over an offscreen canvas. */
	error = kl_text_open(&text, argv[2], argv[3]);
	pixels = calloc((size_t)WIDTH * HEIGHT, sizeof(*pixels));
	if (error != 0 || pixels == NULL)
		return 2;
	error = kl_canvas_init(&canvas, pixels, WIDTH, WIDTH, HEIGHT);
	ui = kl_ui_create();
	if (error != 0 || ui == NULL)
		return 2;
	error = ph_view_init(&view);
	if (error != 0)
		return 2;
	style.canvas = &canvas;
	style.text = &text;
	style.theme = kl_theme_default();
	frame();

	check_edit();
	check_delete();
	check_conversation();
	check_waiting();
	check_dial();
	check_order();
	check_edit_moving();
	check_search();
	check_links();

	ph_view_release(&view);
	kl_ui_destroy(ui);
	kl_canvas_release(&canvas);
	free(pixels);
	kl_text_close(&text);
	ph_store_close();

	printf("phone-view: %d checks\n", checks);
	if (failures != 0) {
		printf("phone-view: FAIL (%d)\n", failures);
		return 1;
	}
	printf("phone-view: PASS\n");
	return 0;
}

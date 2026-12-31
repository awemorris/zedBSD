/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Works the form's Connect and Save of Remote Files' window and the cards of
 * the questions as a user would, with the daemon's client faked: a new SFTP
 * and SMB server, a kept one that failed, a password typed again in a test, a
 * question of another host or server, an alias of the ssh configuration,
 * Cancel, a new key, and that no password stays in memory afterwards.  The
 * window's sources are read into this file, so that their state can be looked
 * at.  A password is never printed.
 *
 *   remotefiles-apply-host-test FONT FALLBACK
 */

#include "userland/desktop/remotefiles/act.c"
#include "userland/desktop/remotefiles/apply.c"
#include "userland/desktop/remotefiles/ask.c"
#include "userland/desktop/remotefiles/form.c"
#include "userland/desktop/remotefiles/view-detail.c"
#include "userland/desktop/remotefiles/view.c"

#include "tests/remotefiles-client-fake.h"

#include <assert.h>

#define HEIGHT		900
#define WIDTH		860

#define SECRET		"s3cret-one"
#define TYPED		"typed-pass"

void keiui_theme_set(unsigned appearance, unsigned accent);
unsigned kl_appearance_get(const struct kl_appearance *appearance);

static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static uint32_t pixels[WIDTH * HEIGHT];
static struct rf_view *view;
static struct rf_act *act;
static struct rf_form *form;
static int failures;
static uint64_t now = 1000000U;

unsigned
kl_appearance_get(const struct kl_appearance *told)
{
	(void)told;
	return KL_APPEARANCE_LIGHT;
}

int
kl_launch(struct kl_app *app, const struct kl_launch_options *options)
{
	(void)app;
	(void)options;
	return 0;
}

/* Records a check that did not hold, never with a secret. */
static void
check(int ok, const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Draws one frame and carries out what was chosen in it, as the window does. */
static void
draw(void)
{
	struct rf_draw frame;
	struct rf_view_wish wish;

	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, WIDTH, WIDTH, HEIGHT) == 0);
	style.canvas = &canvas;
	now += 20000U;
	memset(&frame, 0, sizeof(frame));
	frame.ui = ui;
	frame.style = &style;
	frame.now_us = now;
	rf_view_draw(view, &frame, fake_rf_client(), WIDTH, HEIGHT, &wish);
	if (wish.action != RF_VIEW_NOTHING)
		rf_act_do(act, view, fake_rf_client(), &wish, NULL);
}

static void
settle(void)
{
	draw();
	draw();
	draw();
}

/* What the daemon sent since, then the frames that show it. */
static void
turn(void)
{
	rf_act_step(act, view, fake_rf_client(), 1U);
	settle();
}

/* A key to the widgets, and to the view when no widget takes it. */
static void
key(uint32_t code)
{
	struct kl_event event;
	struct rf_view_wish wish;

	now += 1000000U;
	(void)kl_ui_key(ui, code, 1, 0U);
	draw();
	while (kl_ui_take(ui, &event)) {
		if (event.kind == KL_EVENT_KEY && rf_view_key(view, fake_rf_client(), &event, &wish) && wish.action != RF_VIEW_NOTHING)
			rf_act_do(act, view, fake_rf_client(), &wish, NULL);
	}
	settle();
}

static void
press(uint32_t id)
{
	kl_ui_set_focus(ui, id, 0U);
	settle();
	key(KL_KEY_ENTER);
}

static void
put(enum form_field field, const char *value)
{
	kl_field_set(&form->fields[field], value);
	settle();
}

/* A fresh view and record on an emptied client. */
static void
start(void)
{
	if (ui != NULL) {
		kl_ui_destroy(ui);
		rf_view_close(view);
		rf_act_close(act);
	}
	fake_reset();
	keiui_theme_set(KL_APPEARANCE_LIGHT, 0U);
	style.theme = kl_theme_default();
	style.text = &text;
	style.glass = 0;
	ui = kl_ui_create();
	assert(ui != NULL);
	assert(rf_view_open(&view) == 0);
	assert(rf_act_open(NULL, &act) == 0);
	form = rf_view_form(view);
	settle();
}

/* Starts a new server's form with its server, user and password. */
static void
new_server(int smb, const char *host, const char *password)
{
	start();
	rf_view_show_new(view);
	settle();
	if (smb)
		press(FORM_ID_TYPE + 1U);
	put(FORM_HOST, host);
	put(FORM_USER, "kenji");
	if (password != NULL)
		put(FORM_PASSWORD, password);
}

/* A question the daemon holds. */
static void
ask(uint32_t number, const char *id, enum rf_ask_kind kind, const char *subject, int again)
{
	struct rf_client_question *question;

	assert(fake_client.question_count < FAKE_QUESTIONS);
	question = &fake_client.questions[fake_client.question_count++];
	memset(question, 0, sizeof(*question));
	question->number = number;
	(void)snprintf(question->id, sizeof(question->id), "%s", id);
	(void)snprintf(question->name, sizeof(question->name), "files");
	question->kind = kind;
	(void)snprintf(question->subject, sizeof(question->subject), "%s", subject);
	(void)snprintf(question->detail, sizeof(question->detail), "SHA256:0123456789abcdefghijklmnopqrstuvwxyzABCDEFG");
	question->again = again;
	turn();
}

/* The result of the last request. */
static void
result(int error, const char *word, const char *id)
{
	struct rf_client_result *one;

	one = &fake_client.results[fake_client.result_count++];
	memset(one, 0, sizeof(*one));
	one->ticket = fake_client.next_ticket - 1U;
	one->error = error;
	(void)snprintf(one->word, sizeof(one->word), "%s", word);
	(void)snprintf(one->id, sizeof(one->id), "%s", id);
	turn();
}

/* How often a request starting with a word was made. */
static int
asked_of(const char *word)
{
	size_t index;
	int count;

	count = 0;
	for (index = 0U; index < fake_client.request_count; index++) {
		if (strncmp(fake_client.requests[index], word, strlen(word)) == 0)
			count++;
	}
	return count;
}

static int
holds(const void *memory, size_t size, const char *secret)
{
	return memmem(memory, size, secret, strlen(secret)) != NULL;
}

/* No password stays in what the window keeps. */
static void
check_wiped(const char *secret, const char *what)
{
	check(!holds(act->apply, sizeof(*act->apply), secret), what);
	check(!holds(view->card, sizeof(*view->card), secret), what);
	check(!holds(form, sizeof(*form), secret), what);
	check(!holds(act, sizeof(*act), secret), what);
}

/* A new SFTP server: tested, saved, connected, the typed password sent once to each. */
static void
test_new_sftp(void)
{
	new_server(0, "files.example", SECRET);
	press(FORM_ID_CONNECT);
	check(fake_asked("test ") == 1, "new: tested first");
	check(form->busy, "new: busy");

	ask(11U, "", RF_ASK_PASSWORD, "kenji@files.example", 0);
	check(fake_answered(11U, SECRET) == 1 && fake_client.answer_count == 1U, "new: test answered once with the form's");
	check(!view->card->shown, "new: no card for an answered question");

	result(0, "", "");
	check(fake_asked("save  auto=1 remember=1") == 1, "new: saved after the test");
	(void)fake_server("s1", "files", "off", "");
	result(0, "", "s1");
	check(fake_asked("connect s1 0") == 1, "new: connected after the save");
	result(0, "", "");
	check(view->form_open == VIEW_FORM_NONE && strcmp(view->chosen, "s1") == 0, "new: the details of the new server");
	check(strcmp(act->connecting_id, "s1") == 0, "new: the connection watched");
	check(asked_of("cancel ") == 0, "new: nothing given up");

	(void)snprintf(fake_client.servers[0].now.phase, sizeof(fake_client.servers[0].now.phase), "question");
	ask(12U, "s1", RF_ASK_PASSWORD, "kenji@files.example", 0);
	check(fake_answered(12U, SECRET) == 1 && fake_client.answer_count == 2U, "new: connection answered once with the form's");

	/* A wrong one is asked again and is the user's. */
	ask(13U, "s1", RF_ASK_PASSWORD, "kenji@files.example", 1);
	check(fake_client.answer_count == 2U, "new: not sent twice");
	check(view->card->shown && view->card->question.number == 13U, "new: card for the second");
	check(kl_ui_has_focus(ui, ASK_ID_FIELD, 0U), "new: the card's field takes the keyboard");
	rf_act_do(act, view, fake_rf_client(), &(struct rf_view_wish){ .action = RF_VIEW_REFUSE, .question = 13U }, NULL);
	settle();
	check(fake_asked("cancel 13") == 1 && !view->card->shown, "new: refused and gone");

	(void)snprintf(fake_client.servers[0].now.phase, sizeof(fake_client.servers[0].now.phase), "connected");
	turn();
	check(act->connecting_id[0] == '\0', "new: watch over");
	check_wiped(SECRET, "new: password wiped");
}

/* SMB without a shared folder: the folders listed, one chosen, no second test. */
static void
test_new_smb(void)
{
	new_server(1, "nas", SECRET);
	press(FORM_ID_CONNECT);
	check(fake_asked("test ") == 1, "smb: tested");
	fake_client.share_count = 2U;
	(void)snprintf(fake_client.shares[0].name, sizeof(fake_client.shares[0].name), "docs");
	(void)snprintf(fake_client.shares[1].name, sizeof(fake_client.shares[1].name), "music");
	result(0, "", "");
	check(form->share_count == 2U && !form->busy && asked_of("save ") == 0, "smb: folders listed, nothing saved");

	put(FORM_SHARE, "docs");
	press(FORM_ID_CONNECT);
	check(fake_asked("test ") == 1 && asked_of("save ") == 1, "smb: saved without another test");
	(void)fake_server("s2", "nas", "off", "");
	result(0, "", "s2");
	result(0, "", "");
	ask(14U, "s2", RF_ASK_PASSWORD, "kenji@nas", 0);
	check(fake_answered(14U, SECRET) == 1, "smb: connection answered with the form's");
	check(!holds(act->apply, sizeof(*act->apply), SECRET), "smb: used and wiped");
}

/* A kept server that failed and was renamed: tested, disconnected, saved, connected. */
static void
test_edit_failed(void)
{
	struct rf_client_server *server;

	start();
	server = fake_server("s3", "old", "failed", "password");
	(void)snprintf(server->entry.place.user, sizeof(server->entry.place.user), "kenji");
	turn();
	press(DETAIL_ID_EDIT);
	check(view->form_open == VIEW_FORM_EDIT, "edit: form open");
	put(FORM_NAME, "renamed");
	put(FORM_PASSWORD, SECRET);
	press(FORM_ID_CONNECT);
	check(fake_asked("test s3") == 1, "edit: tested");
	result(0, "", "");
	check(fake_asked("disconnect s3 now") == 1 && asked_of("save ") == 0, "edit: ended before saving");
	result(EALREADY, "", "");
	check(asked_of("save s3") == 1, "edit: saved");
	result(0, "", "s3");
	check(fake_asked("connect s3 0") == 1, "edit: connected");
	result(0, "", "");
	check(view->form_open == VIEW_FORM_NONE, "edit: form closed");
	check(act->connecting_failed_before, "edit: stood failed before");
	turn();
	check(strcmp(act->connecting_id, "s3") == 0, "edit: still watched at the old failure");
}

/* A password typed into the test's card serves the connection too. */
static void
test_typed(void)
{
	new_server(0, "files.example", NULL);
	press(FORM_ID_CONNECT);
	ask(21U, "", RF_ASK_PASSWORD, "kenji@files.example", 0);
	check(fake_client.answer_count == 0U, "typed: nothing to send");
	check(view->card->shown, "typed: card in the form");
	check(kl_ui_has_focus(ui, ASK_ID_FIELD, 0U), "typed: the card's field takes the keyboard");
	kl_field_set(&view->card->field, TYPED);
	key(KL_KEY_ENTER);
	check(fake_answered(21U, TYPED) == 1 && !view->card->shown, "typed: answered from the card");
	check(!holds(view->card, sizeof(*view->card), TYPED), "typed: card wiped");

	result(0, "", "");
	(void)fake_server("s4", "files", "off", "");
	result(0, "", "s4");
	result(0, "", "");
	ask(22U, "s4", RF_ASK_PASSWORD, "kenji@files.example", 0);
	check(fake_answered(22U, TYPED) == 1, "typed: the connection gets it");
	result(0, "", "");
	check(!holds(act->apply, sizeof(*act->apply), TYPED), "typed: used and wiped");
}

/* Another host's or another server's question gets nothing by itself. */
static void
test_other(void)
{
	new_server(0, "files.example", SECRET);
	press(FORM_ID_CONNECT);
	ask(31U, "", RF_ASK_PASSWORD, "kenji@evil.example", 0);
	check(fake_client.answer_count == 0U && view->card->shown, "other: another host of a test is the user's");
	check(holds(view->card, sizeof(*view->card), "kenji@evil.example"), "other: the card names the host");
	fake_client.question_count = 0U;
	turn();

	result(0, "", "");
	(void)fake_server("s5", "files", "off", "");
	result(0, "", "s5");
	result(0, "", "");
	ask(32U, "other", RF_ASK_PASSWORD, "kenji@files.example", 0);
	check(fake_client.answer_count == 0U, "other: another server's is not answered");
	ask(33U, "s5", RF_ASK_PASSPHRASE, "/home/kei/.ssh/id_ed25519", 0);
	check(fake_client.answer_count == 0U && view->card->shown && view->card->question.number == 33U, "other: a passphrase not typed is the user's");
	ask(34U, "s5", RF_ASK_CERTIFICATE, "files.example", 0);
	check(fake_asked("cancel 34") == 1, "other: a certificate is given up");
}

/* An alias of the ssh configuration: the card shows, the user's answer connects, nothing is sent by itself. */
static void
test_alias(void)
{
	new_server(0, "work", SECRET);
	press(FORM_ID_CONNECT);
	ask(41U, "", RF_ASK_PASSWORD, "kenji@real-host.internal", 0);
	check(fake_client.answer_count == 0U, "alias: the form's password not sent");
	check(view->card->shown && kl_ui_has_focus(ui, ASK_ID_FIELD, 0U), "alias: card");
	kl_field_set(&view->card->field, TYPED);
	key(KL_KEY_ENTER);
	check(fake_answered(41U, TYPED) == 1 && fake_answered(41U, SECRET) == 0, "alias: the typed one sent");

	result(0, "", "");
	(void)fake_server("s6", "work", "off", "");
	result(0, "", "s6");
	result(0, "", "");
	ask(42U, "s6", RF_ASK_PASSWORD, "kenji@real-host.internal", 0);
	check(fake_client.answer_count == 1U && view->card->shown && view->card->question.number == 42U, "alias: the connection asks the user");
	kl_field_set(&view->card->field, TYPED);
	key(KL_KEY_ENTER);
	check(fake_answered(42U, TYPED) == 1, "alias: the user's answer sent");
	(void)snprintf(fake_client.servers[0].now.phase, sizeof(fake_client.servers[0].now.phase), "connected");
	turn();
	check_wiped(TYPED, "alias: wiped");
	check_wiped(SECRET, "alias: the form's wiped");
}

/* Cancel gives up the test's question, and what comes late does nothing. */
static void
test_cancel(void)
{
	struct rf_client_server *server;

	new_server(0, "files.example", SECRET);
	press(FORM_ID_CONNECT);
	ask(51U, "", RF_ASK_NEW_KEY, "files.example", 0);
	check(view->card->shown, "cancel: card");
	press(FORM_ID_CANCEL);
	check(fake_asked("cancel 51") >= 1 && !form->busy && view->form_open == VIEW_FORM_NEW, "cancel: given up, the form stays");
	result(0, "", "");
	check(asked_of("save ") == 0, "cancel: a late result saves nothing");
	fake_client.question_count = 0U;
	ask(52U, "", RF_ASK_PASSWORD, "kenji@files.example", 0);
	check(fake_asked("cancel 52") == 1 && fake_client.answer_count == 0U, "cancel: a late question given up");
	check(!holds(act->apply, sizeof(*act->apply), SECRET), "cancel: wiped");

	/* Leaving an unchanged form that is busy stops it too. */
	start();
	server = fake_server("s7", "kept", "off", "");
	(void)server;
	turn();
	press(DETAIL_ID_EDIT);
	press(FORM_ID_CONNECT);
	check(fake_asked("test s7") == 1, "leave: tested");
	ask(53U, "", RF_ASK_PASSWORD, "kenji@host", 0);
	kl_ui_clear_focus(ui);
	settle();
	key(KL_KEY_ESC);
	check(view->form_open == VIEW_FORM_NONE, "leave: form closed");
	check(fake_asked("cancel 53") >= 1, "leave: its question given up");
}

/* A new key's card never takes the keyboard, and Enter does not accept it. */
static void
test_new_key(void)
{
	new_server(0, "files.example", NULL);
	press(FORM_ID_CONNECT);
	kl_ui_set_focus(ui, ASK_ID_CONNECT, 0U);
	ask(61U, "", RF_ASK_NEW_KEY, "files.example", 0);
	check(view->card->shown, "key: card");
	check(!kl_ui_has_focus(ui, ASK_ID_CONNECT, 0U) && !kl_ui_has_focus(ui, ASK_ID_CANCEL, 0U), "key: no button focused");
	kl_ui_clear_focus(ui);
	settle();
	key(KL_KEY_ENTER);
	key(KL_KEY_ENTER);
	check(fake_client.answer_count == 0U && asked_of("cancel ") == 0, "key: Enter does nothing");

	press(ASK_ID_CONNECT);
	check(fake_answered(61U, NULL) == 1, "key: accepted without a secret");

	/* In the details Enter does not start another connection either. */
	start();
	(void)fake_server("s8", "kept", "question", "");
	ask(62U, "s8", RF_ASK_NEW_KEY, "host", 0);
	check(view->card->shown, "key: card in the details");
	kl_ui_clear_focus(ui);
	settle();
	key(KL_KEY_ENTER);
	check(asked_of("connect ") == 0 && fake_client.answer_count == 0U, "key: Enter in the details does nothing");
}

int
main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: remotefiles-apply-host-test FONT FALLBACK\n");
		return 2;
	}
	assert(kl_text_open(&text, argv[1], argv[2]) == 0);

	test_new_sftp();
	test_new_smb();
	test_edit_failed();
	test_typed();
	test_other();
	test_alias();
	test_cancel();
	test_new_key();

	kl_ui_destroy(ui);
	rf_view_close(view);
	rf_act_close(act);
	kl_canvas_release(&canvas);
	kl_text_close(&text);
	if (failures != 0) {
		printf("remotefiles-apply: FAIL (%d)\n", failures);
		return 1;
	}
	printf("remotefiles-apply: PASS\n");
	return 0;
}

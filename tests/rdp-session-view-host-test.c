/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws every card of the Remote Desktop connection window into pictures, in
 * English, Japanese and a long made-up language, in a wide and a narrow
 * window, and checks that nothing is drawn outside the card; then checks what
 * the keys, the clicks and the sign-in fields choose.
 *
 *   rdp-session-view-host-test OUTDIR FONT FALLBACK
 */

#include "userland/desktop/rdp/session-view.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define GROUND		0xff181c20U
#define GUARD		SESSION_VIEW_GUARD_US
#define BUTTON_MIN	80
#define BUTTON_GAP	10
#define PADDING		26

/* The English texts of the cards, with their Japanese. */
static const char *const texts[][2] = {
	{ "Connecting to {1}...", "{1} に接続しています..." },
	{ "Cancel", "やめる" },
	{ "Sign in to {1}", "{1} にサインイン" },
	{ "Could not sign in", "サインインできませんでした" },
	{ "The user name or the password is wrong.", "ユーザー名かパスワードが違います。" },
	{ "User name", "ユーザー名" },
	{ "Password", "パスワード" },
	{ "Close", "閉じる" },
	{ "Connect", "接続" },
	{ "Try Again", "やり直す" },
	{ "This is the first connection to this computer", "この相手に接続するのは初めてです" },
	{ "Make sure that {1} is the computer you mean. It is safe to connect when that computer shows the same fingerprint.",
	  "{1} が本物か確かめてください。相手のコンピュータに表示される指紋と同じなら、接続して問題ありません。" },
	{ "You will not be asked again for the same fingerprint.", "次からは、同じ指紋なら聞きません。" },
	{ "Remember and Connect", "覚えて接続" },
	{ "The certificate of this computer has changed", "相手の証明書が前と変わりました" },
	{ "Another computer may be pretending to be {1}. Do not connect unless you know that its certificate was made again.",
	  "{1} になりすました別のコンピュータかもしれません。相手の証明書を作り直した覚えがない時は、接続しないでください。" },
	{ "Before: {1}", "前: {1}" },
	{ "Now: {1}", "今: {1}" },
	{ "Your password has not been sent.", "パスワードはまだ送っていません。" },
	{ "Remember the New Certificate and Connect", "新しい証明書を覚えて接続" },
	{ "Do Not Connect", "接続しない" },
	{ "Could not connect", "接続できませんでした" },
	{ "The connection has ended", "接続が終わりました" },
	{ "The address of {1} was not found. Check the address.", "{1} のアドレスが見つかりません。アドレスを確かめてください。" },
	{ "{1} refused the connection to port {2}. Check that its Remote Desktop is running and that the port is right.",
	  "{1} のポート {2} が接続を断りました。相手のリモートデスクトップが動いているか、ポート番号が正しいか確かめてください。" },
	{ "{1} cannot be reached. Check the network.", "{1} に届きません。ネットワークを確かめてください。" },
	{ "{1} did not answer.", "{1} から応答がありません。" },
	{ "A secure connection to {1} could not be made.", "{1} との安全な接続を作れませんでした。" },
	{ "{1} asks for Network Level Authentication, which this version does not support yet.",
	  "{1} はネットワークレベル認証を求めています。この版はまだ対応していません。" },
	{ "{1} does not offer a secure connection, so nothing was sent to it.", "{1} は安全な接続を提供しないので、何も送っていません。" },
	{ "This computer could not start its video decoder.", "このコンピュータの動画の decoder を始められませんでした。" },
	{ "{1} sent something this program does not understand.", "{1} がこのアプリの分からないものを送りました。" },
	{ "There is not enough memory.", "メモリが足りません。" },
	{ "{1} closed the connection.", "{1} が接続を閉じました。" },
	{ "Code: {1}", "コード: {1}" },
	{ "The remembered certificates could not be read or written: {1}", "覚えた証明書を読み書きできませんでした: {1}" },
};
#define TEXTS (sizeof(texts) / sizeof(texts[0]))

/* One card to draw. */
struct scene {
	const char *name;
	enum session_card card;
	enum rdp_end_reason reason;
	uint32_t error_info;
	int refused;
	int connected;
	int store_error;
	int no_user;
};

static const struct scene scenes[] = {
	{ "connecting", SESSION_CARD_CONNECTING, RDP_END_NONE, 0U, 0, 0, 0, 0 },
	{ "sign-in", SESSION_CARD_SIGN_IN, RDP_END_NONE, 0U, 0, 0, 0, 0 },
	{ "sign-in-no-user", SESSION_CARD_SIGN_IN, RDP_END_NONE, 0U, 0, 0, 0, 1 },
	{ "sign-in-refused", SESSION_CARD_SIGN_IN, RDP_END_AUTH, 0U, 1, 0, 0, 0 },
	{ "cert-new", SESSION_CARD_CERT_NEW, RDP_END_CERT_UNKNOWN, 0U, 0, 0, 0, 0 },
	{ "cert-changed", SESSION_CARD_CERT_CHANGED, RDP_END_CERT_CHANGED, 0U, 0, 0, 0, 0 },
	{ "resolve", SESSION_CARD_ENDED, RDP_END_RESOLVE, 0U, 0, 0, 0, 0 },
	{ "refused", SESSION_CARD_ENDED, RDP_END_REFUSED, 0U, 0, 0, 0, 0 },
	{ "unreachable", SESSION_CARD_ENDED, RDP_END_UNREACHABLE, 0U, 0, 0, 0, 0 },
	{ "timeout", SESSION_CARD_ENDED, RDP_END_TIMEOUT, 0U, 0, 0, 0, 0 },
	{ "tls", SESSION_CARD_ENDED, RDP_END_TLS, 0U, 0, 0, 0, 0 },
	{ "need-nla", SESSION_CARD_ENDED, RDP_END_NEED_NLA, 0U, 0, 0, 0, 0 },
	{ "no-tls", SESSION_CARD_ENDED, RDP_END_NO_TLS, 0U, 0, 0, 0, 0 },
	{ "decoder", SESSION_CARD_ENDED, RDP_END_DECODER, 0U, 0, 0, 0, 0 },
	{ "protocol", SESSION_CARD_ENDED, RDP_END_PROTOCOL, 0U, 0, 0, 0, 0 },
	{ "memory", SESSION_CARD_ENDED, RDP_END_MEMORY, 0U, 0, 0, 0, 0 },
	{ "closed-code", SESSION_CARD_ENDED, RDP_END_CLOSED, 0x10U, 0, 0, 0, 0 },
	{ "ended", SESSION_CARD_ENDED, RDP_END_CLOSED, 0U, 0, 1, 0, 0 },
	{ "store-error", SESSION_CARD_ENDED, RDP_END_NONE, 0U, 0, 0, EACCES, 0 },
};
#define SCENES (sizeof(scenes) / sizeof(scenes[0]))

/* The host has no compositor: the light appearance. */
unsigned kl_appearance_get(const struct kl_appearance *appearance);

static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static uint32_t pixels[640 * 640];
static struct rdp_host_entry target;
static const char *out_dir;
static int failures;

/* Records a check that did not hold. */
static void
check(int ok, const char *what, const char *detail)
{
	if (ok)
		return;
	printf("FAIL: %s: %s\n", what, detail);
	failures++;
}

/* Writes the Japanese catalog and a long one, DIRECTORY/LANGUAGE/rdp.tr. */
static void
write_catalogs(const char *directory)
{
	char path[2048];
	FILE *file;
	size_t index;
	size_t language;
	static const char *const names[] = { "ja", "xx" };

	(void)mkdir(directory, 0700);
	for (language = 0; language < 2; language++) {
		(void)snprintf(path, sizeof(path), "%s/%s", directory, names[language]);
		(void)mkdir(path, 0700);
		(void)snprintf(path, sizeof(path), "%s/%s/rdp.tr", directory, names[language]);
		file = fopen(path, "w");
		assert(file != NULL);
		for (index = 0; index < TEXTS; index++) {
			if (language == 0)
				fprintf(file, "msg\t%s\t%s\n", texts[index][0], texts[index][1]);
			else
				fprintf(file, "msg\t%s\t%s Überlangewortzusammensetzungohnejedeleerstelle %s\n",
				    texts[index][0], texts[index][0], texts[index][0]);
		}
		assert(fclose(file) == 0);
	}
}

/* Writes the canvas as a PPM picture. */
static void
write_picture(const char *name, int width, int height)
{
	char path[2048];
	FILE *file;
	uint32_t pixel;
	int x;
	int y;

	(void)snprintf(path, sizeof(path), "%s/%s.ppm", out_dir, name);
	file = fopen(path, "wb");
	assert(file != NULL);
	fprintf(file, "P6\n%d %d\n255\n", width, height);
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			pixel = pixels[y * width + x];
			fputc((int)((pixel >> 16) & 0xffU), file);
			fputc((int)((pixel >> 8) & 0xffU), file);
			fputc((int)(pixel & 0xffU), file);
		}
	}
	assert(fclose(file) == 0);
}

/* Nothing outside the card, and the card's margins are its ground. */
static void
check_card(const struct session_view *view, int width, int height, const char *name)
{
	const struct kl_rect *panel;
	uint32_t ground;
	uint32_t pixel;
	int outside;
	int margin;
	int x;
	int y;

	panel = &view->panel;
	check(panel->x >= 0 && panel->x + panel->width <= width, "card inside the window's width", name);
	ground = style.theme->panel;
	outside = 0;
	margin = 0;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			pixel = pixels[y * width + x];
			if (x < panel->x || x >= panel->x + panel->width || y < panel->y || y >= panel->y + panel->height) {
				if (pixel != GROUND)
					outside++;
				continue;
			}
			if (y >= panel->y + 16 && y < panel->y + panel->height - 16 &&
			    (x < panel->x + 8 || x >= panel->x + panel->width - 8) && pixel != ground)
				margin++;
			if (x >= panel->x + 16 && x < panel->x + panel->width - 16 &&
			    (y < panel->y + 8 || y >= panel->y + panel->height - 8) && y < height && pixel != ground)
				margin++;
		}
	}
	check(outside == 0, "nothing outside the card", name);
	check(margin == 0, "nothing in the card's margins", name);
}

/* Sets a view up for a scene and shows it at now. */
static void
scene_show(struct session_view *view, const struct scene *scene, uint64_t now)
{
	static struct rdp_host_entry shown;
	static const char *const old_print = "3f9a21c477e05b1d90ac4e62d81307bfa65c12e98d40f37b6620c95e1ba874d1";
	static const char *const new_print = "c07e88b24f16a93d111122223333444455556666777788889999aaaa50e72b9c";

	shown = target;
	if (scene->no_user)
		shown.user[0] = '\0';
	memset(view, 0, sizeof(*view));
	view->target = &shown;
	view->end.reason = scene->reason;
	view->end.error_info = scene->error_info;
	view->refused = scene->refused;
	view->connected = scene->connected;
	view->store_error = scene->store_error;
	if (scene->card == SESSION_CARD_CERT_NEW)
		(void)snprintf(view->end.fingerprint, sizeof(view->end.fingerprint), "%s", old_print);
	if (scene->card == SESSION_CARD_CERT_CHANGED) {
		(void)snprintf(view->known, sizeof(view->known), "%s", old_print);
		(void)snprintf(view->end.fingerprint, sizeof(view->end.fingerprint), "%s", new_print);
	}
	kl_ui_destroy(ui);
	ui = kl_ui_create();
	assert(ui != NULL);
	session_view_show(view, ui, scene->card, now);
}

/* Draws one frame at a size. */
static enum session_action
draw(struct session_view *view, int width, int height, uint64_t now)
{
	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, (size_t)width, width, height) == 0);
	style.canvas = &canvas;
	return session_view_draw(view, ui, &style, width, height, now);
}

/* Every card in every language and size. */
static void
test_pictures(const char *catalogs)
{
	static const char *const languages[] = { "en", "ja", "xx" };
	static const int sizes[][2] = { { 640, 420 }, { 360, 640 } };
	struct session_view view;
	char name[128];
	size_t language;
	size_t size;
	size_t index;
	int width;
	int height;

	for (language = 0; language < 3; language++) {
		if (language == 0) {
			kl_tr_close();
		} else {
			assert(kl_tr_open_directory(catalogs, "rdp", languages[language]) == 0);
			assert(strcmp(kl_tr("Password"), "Password") != 0);
		}
		for (size = 0; size < 2; size++) {
			width = sizes[size][0];
			height = sizes[size][1];
			for (index = 0; index < SCENES; index++) {
				(void)snprintf(name, sizeof(name), "%s-%dx%d-%s", languages[language], width, height, scenes[index].name);
				scene_show(&view, &scenes[index], 0U);
				(void)draw(&view, width, height, 1000000U);
				(void)draw(&view, width, height, 1000000U);
				check_card(&view, width, height, name);
				if (language < 2)
					check(view.panel.y + view.panel.height <= height, "card fits the window", name);
				else if (view.panel.y + view.panel.height > height)
					printf("note: %s: the card is taller than the window\n", name);
				write_picture(name, width, height);
			}
		}
	}
	kl_tr_close();
}

/* The scene of a name. */
static const struct scene *
scene_named(const char *name)
{
	size_t index;

	for (index = 0; index < SCENES; index++) {
		if (strcmp(scenes[index].name, name) == 0)
			return &scenes[index];
	}
	assert(0);
	return NULL;
}

/* What the keys choose on their own, and which of them the widgets may see. */
static void
test_keys(void)
{
	struct session_view view;
	uint64_t shown;

	shown = 5000000U;
	scene_show(&view, scene_named("cert-changed"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_CLOSE, "Enter does not connect", "changed");
	check(session_view_key(&view, KL_KEY_KPENTER, 0, shown + GUARD) == SESSION_ACTION_CLOSE, "keypad Enter does not connect", "changed");
	check(session_view_key(&view, KL_KEY_ESC, 0, shown + GUARD) == SESSION_ACTION_CLOSE, "Esc closes", "changed");
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD - 1U) == SESSION_ACTION_NONE, "no key within 500 ms", "changed");
	check(session_view_key(&view, KL_KEY_ESC, 0, shown + 100000U) == SESSION_ACTION_NONE, "no Esc within 500 ms", "changed");
	check(session_view_holds(&view, KL_KEY_SPACE, 0, shown + 100000U) == 1, "Space held within 500 ms", "changed");
	check(session_view_key(&view, KL_KEY_ENTER, 1, shown + 10U * GUARD) == SESSION_ACTION_NONE, "no repeated Enter", "changed");
	check(session_view_holds(&view, KL_KEY_ENTER, 1, shown + GUARD) == 1, "repeated Enter held", "changed");
	check(session_view_holds(&view, KL_KEY_ENTER, 0, shown + GUARD) == 1, "Enter is the view's", "changed");
	check(session_view_holds(&view, KL_KEY_SPACE, 1, shown + GUARD) == 1, "repeated Space held", "changed");

	scene_show(&view, scene_named("cert-new"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_TRUST, "Enter remembers", "new");
	check(session_view_key(&view, KL_KEY_ESC, 0, shown + GUARD) == SESSION_ACTION_CLOSE, "Esc closes", "new");
	check(session_view_key(&view, KL_KEY_ENTER, 1, shown + GUARD) == SESSION_ACTION_NONE, "no repeated Enter", "new");
	check(session_view_key(&view, 30U, 0, shown + GUARD) == SESSION_ACTION_NONE, "a letter chooses nothing", "new");

	scene_show(&view, scene_named("connecting"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_CLOSE, "Enter cancels", "connecting");
	scene_show(&view, scene_named("refused"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_RETRY, "Enter retries", "ended");

	scene_show(&view, scene_named("sign-in"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_NONE, "sign-in Enter is the field's", "sign-in");
	check(session_view_holds(&view, KL_KEY_ENTER, 0, shown + GUARD) == 0, "sign-in Enter reaches the field", "sign-in");
	check(session_view_holds(&view, KL_KEY_ENTER, 1, shown + GUARD) == 1, "sign-in repeated Enter held", "sign-in");
	check(session_view_holds(&view, KL_KEY_ESC, 0, shown + GUARD) == 1, "Esc is the view's", "sign-in");
}

/* Presses a key into the widgets and draws the frame that answers it. */
static enum session_action
press(struct session_view *view, uint32_t key, uint64_t now)
{
	(void)kl_ui_key(ui, key, 1, 0U);
	(void)kl_ui_key(ui, key, 0, 0U);
	return draw(view, 640, 420, now);
}

/* Clicks a point and draws the frame that answers it. */
static enum session_action
click(struct session_view *view, int x, int y, uint64_t now)
{
	(void)kl_ui_pointer_motion(ui, x, y);
	(void)kl_ui_pointer_button(ui, 1, now);
	(void)kl_ui_pointer_button(ui, 0, now);
	return draw(view, 640, 420, now);
}

/* The fields, the focused button and clicks. */
static void
test_widgets(void)
{
	struct session_view view;
	const unsigned char *bytes;
	enum session_action action;
	uint64_t shown;
	uint64_t later;
	size_t index;
	int right_width;
	int left_width;
	int x;
	int y;

	shown = 5000000U;
	later = shown + 2U * GUARD;

	/* Enter in the password field connects, with what was typed. */
	scene_show(&view, scene_named("sign-in"), shown);
	(void)draw(&view, 640, 420, later);
	action = press(&view, 30U, later);
	check(action == SESSION_ACTION_NONE && view.password.length == 1U, "typing into the password", "sign-in");
	action = press(&view, KL_KEY_ENTER, later);
	check(action == SESSION_ACTION_RETRY, "field Enter connects", "sign-in");
	check(view.password.secret == 1, "the password is secret", "sign-in");

	/* The erased field holds nothing. */
	session_view_wipe(&view);
	bytes = (const unsigned char *)&view.password;
	for (index = 0; index < sizeof(view.password); index++) {
		if (bytes[index] != 0U)
			break;
	}
	check(index == sizeof(view.password), "wiped field is zero", "sign-in");

	/* With no user the name's field comes first. */
	scene_show(&view, scene_named("sign-in-no-user"), shown);
	(void)draw(&view, 640, 420, later);
	(void)press(&view, 30U, later);
	check(view.user.length == 1U && view.password.length == 0U, "the name's field has the keyboard", "no-user");

	/* Enter while the card is new does nothing. */
	scene_show(&view, scene_named("sign-in"), shown);
	(void)draw(&view, 640, 420, shown);
	action = press(&view, KL_KEY_ENTER, shown + 100000U);
	check(action == SESSION_ACTION_NONE, "field Enter within 500 ms", "sign-in");

	/* Tab from the password goes to Close. */
	scene_show(&view, scene_named("sign-in"), shown);
	(void)draw(&view, 640, 420, later);
	(void)press(&view, 15U, later);
	action = press(&view, KL_KEY_ENTER, later);
	check(action == SESSION_ACTION_CLOSE, "Tab and Enter on Close", "sign-in");

	/* On a changed certificate the keyboard is on Do Not Connect. */
	scene_show(&view, scene_named("cert-changed"), shown);
	(void)draw(&view, 640, 420, later);
	action = press(&view, KL_KEY_SPACE, later);
	check(action == SESSION_ACTION_CLOSE, "Space on the default does not connect", "changed");

	/* The buttons at the bottom right: the right one and the one left of it. */
	scene_show(&view, scene_named("cert-changed"), shown);
	(void)draw(&view, 640, 420, later);
	right_width = kl_button_width(&style, "Do Not Connect");
	if (right_width < BUTTON_MIN)
		right_width = BUTTON_MIN;
	x = view.panel.x + view.panel.width - PADDING - 10;
	y = view.panel.y + view.panel.height - PADDING - 10;
	check(click(&view, x, y, shown + 1000U) == SESSION_ACTION_NONE, "no click within 500 ms", "changed");
	check(click(&view, x, y, later) == SESSION_ACTION_CLOSE, "Do Not Connect clicked", "changed");
	left_width = kl_button_width(&style, "Remember the New Certificate and Connect");
	if (left_width + BUTTON_GAP + right_width > view.panel.width - 2 * PADDING)
		y -= style.theme->control_height + BUTTON_GAP;
	else
		x -= right_width + BUTTON_GAP;
	check(click(&view, x, y, later + 1000000U) == SESSION_ACTION_TRUST, "Remember the New Certificate clicked", "changed");
}

unsigned
kl_appearance_get(const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

int
main(int argc, char **argv)
{
	char catalogs[1024];
	int error;

	if (argc != 4) {
		fprintf(stderr, "usage: rdp-session-view-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}
	out_dir = argv[1];
	(void)snprintf(catalogs, sizeof(catalogs), "%s/tr", out_dir);
	write_catalogs(catalogs);

	error = kl_text_open(&text, argv[2], argv[3]);
	assert(error == 0);
	ui = kl_ui_create();
	assert(ui != NULL);
	style.text = &text;
	style.theme = kl_theme_default();
	style.glass = 0;
	error = rdp_hosts_parse_target("awe@desk.example:3390", 3389U, &target);
	assert(error == 0);

	test_pictures(catalogs);
	test_keys();
	test_widgets();

	kl_canvas_release(&canvas);
	kl_ui_destroy(ui);
	kl_text_close(&text);
	if (failures != 0) {
		printf("rdp-session-view: FAIL (%d)\n", failures);
		return 1;
	}
	printf("rdp-session-view: PASS\n");
	return 0;
}

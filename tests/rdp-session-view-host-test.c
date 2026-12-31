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
	{ "{1} asks for a sign-in method this program does not support.",
	  "{1} は、このプログラムが対応していないサインインの方法を求めています。" },
	{ "{1} does not offer a secure connection, so nothing was sent to it.", "{1} は安全な接続を提供しないので、何も送っていません。" },
	{ "Your password on {1} has expired. Change it on that computer, then connect again.",
	  "{1} のパスワードの期限が切れています。そのコンピュータで変えてから、もう一度接続してください。" },
	{ "Your account on {1} is locked. Wait a while or ask its administrator.",
	  "{1} のアカウントがロックされています。しばらく待つか、管理者に聞いてください。" },
	{ "Your account on {1} is disabled or has expired.",
	  "{1} のアカウントは無効か、期限が切れています。" },
	{ "{1} does not let this account sign in this way. An account without a password cannot be used.",
	  "{1} は、このアカウントでの接続を許していません。パスワードの無いアカウントは使えません。" },
	{ "{1} did not accept the sign-in.",
	  "{1} はサインインを受け付けませんでした。" },
	{ "This account is not allowed to use Remote Desktop on {1}.",
	  "このアカウントは、{1} のリモート デスクトップの使用を許されていません。" },
	{ "{1} uses an old, unsafe sign-in method. Update that computer. Your password was not sent.",
	  "{1} は古く安全でないサインインの方法を使っています。そのコンピュータを更新してください。パスワードは送っていません。" },
	{ "The connection to {1} may have been tampered with. Your password was not sent.",
	  "{1} への接続が途中で書き換えられた可能性があります。パスワードは送っていません。" },
	{ "The connection to {1} may have been tampered with. Your password was sent. If you did not expect this, change it.",
	  "{1} への接続が途中で書き換えられた可能性があります。パスワードは送信済みです。心当たりが無ければ、パスワードを変えてください。" },
	{ "{1} needs a Remote Desktop license that this program cannot provide.",
	  "{1} には、このプログラムでは用意できないリモート デスクトップのライセンスが必要です。" },
	{ "{1} sends its screen in a form this program does not support.",
	  "{1} の画面の送り方に、このプログラムは対応していません。" },
	{ "This computer could not start its video decoder.", "このコンピュータの動画の decoder を始められませんでした。" },
	{ "{1} sent something this program does not understand.", "{1} がこのアプリの分からないものを送りました。" },
	{ "There is not enough memory.", "メモリが足りません。" },
	{ "{1} closed the connection.", "{1} が接続を閉じました。" },
	{ "You were signed out of {1}.", "{1} からサインアウトしました。" },
	{ "{1} ended the session because of its time limit.", "時間の制限のため、{1} がセッションを終えました。" },
	{ "Someone else connected to {1}, so this connection ended.", "他の人が {1} に接続したため、この接続は終わりました。" },
	{ "{1} is shutting down or restarting.", "{1} は終了または再起動しています。" },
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
	int credentials_sent;
	int refused;
	int connected;
	int store_error;
	int no_user;
};

/* Every card, with the end that shows it. */
static const struct scene scenes[] = {
	{ "connecting", SESSION_CARD_CONNECTING, RDP_END_NONE, 0U, 0, 0, 0, 0, 0 },
	{ "sign-in", SESSION_CARD_SIGN_IN, RDP_END_NONE, 0U, 0, 0, 0, 0, 0 },
	{ "sign-in-no-user", SESSION_CARD_SIGN_IN, RDP_END_NONE, 0U, 0, 0, 0, 0, 1 },
	{ "sign-in-refused", SESSION_CARD_SIGN_IN, RDP_END_AUTH, 0U, 0, 1, 0, 0, 0 },
	{ "cert-new", SESSION_CARD_CERT_NEW, RDP_END_CERT_UNKNOWN, 0U, 0, 0, 0, 0, 0 },
	{ "cert-changed", SESSION_CARD_CERT_CHANGED, RDP_END_CERT_CHANGED, 0U, 0, 0, 0, 0, 0 },
	{ "resolve", SESSION_CARD_ENDED, RDP_END_RESOLVE, 0U, 0, 0, 0, 0, 0 },
	{ "refused", SESSION_CARD_ENDED, RDP_END_REFUSED, 0U, 0, 0, 0, 0, 0 },
	{ "unreachable", SESSION_CARD_ENDED, RDP_END_UNREACHABLE, 0U, 0, 0, 0, 0, 0 },
	{ "timeout", SESSION_CARD_ENDED, RDP_END_TIMEOUT, 0U, 0, 0, 0, 0, 0 },
	{ "tls", SESSION_CARD_ENDED, RDP_END_TLS, 0U, 0, 0, 0, 0, 0 },
	{ "need-nla", SESSION_CARD_ENDED, RDP_END_NEED_NLA, 0U, 0, 0, 0, 0, 0 },
	{ "no-tls", SESSION_CARD_ENDED, RDP_END_NO_TLS, 0U, 0, 0, 0, 0, 0 },
	{ "account-expired", SESSION_CARD_ENDED, RDP_END_ACCOUNT, 0xC0000071U, 0, 0, 0, 0, 0 },
	{ "account-locked", SESSION_CARD_ENDED, RDP_END_ACCOUNT, 0xC0000234U, 0, 0, 0, 0, 0 },
	{ "account-disabled", SESSION_CARD_ENDED, RDP_END_ACCOUNT, 0xC0000072U, 0, 0, 0, 0, 0 },
	{ "account-disallowed", SESSION_CARD_ENDED, RDP_END_ACCOUNT, 0xC000006EU, 0, 0, 0, 0, 0 },
	{ "account-other", SESSION_CARD_ENDED, RDP_END_ACCOUNT, 0xC0000418U, 0, 0, 0, 0, 0 },
	{ "denied", SESSION_CARD_ENDED, RDP_END_DENIED, 5U, 1, 0, 0, 0, 0 },
	{ "old-security", SESSION_CARD_ENDED, RDP_END_OLD_SECURITY, 4U, 0, 0, 0, 0, 0 },
	{ "not-genuine-unsent", SESSION_CARD_ENDED, RDP_END_NOT_GENUINE, 0U, 0, 0, 0, 0, 0 },
	{ "not-genuine-sent", SESSION_CARD_ENDED, RDP_END_NOT_GENUINE, 1U, 1, 0, 0, 0, 0 },
	{ "license", SESSION_CARD_ENDED, RDP_END_LICENSE, 0x100U, 1, 0, 0, 0, 0 },
	{ "graphics", SESSION_CARD_ENDED, RDP_END_GRAPHICS, 0U, 1, 0, 0, 0, 0 },
	{ "decoder", SESSION_CARD_ENDED, RDP_END_DECODER, 0U, 0, 0, 0, 0, 0 },
	{ "protocol", SESSION_CARD_ENDED, RDP_END_PROTOCOL, 0U, 0, 0, 0, 0, 0 },
	{ "memory", SESSION_CARD_ENDED, RDP_END_MEMORY, 0U, 0, 0, 0, 0, 0 },
	{ "closed-code", SESSION_CARD_ENDED, RDP_END_CLOSED, 0x10U, 0, 0, 0, 0, 0 },
	{ "ended", SESSION_CARD_ENDED, RDP_END_CLOSED, 0U, 0, 0, 1, 0, 0 },
	{ "signed-out", SESSION_CARD_ENDED, RDP_END_CLOSED, 0xCU, 1, 0, 1, 0, 0 },
	{ "time-limit", SESSION_CARD_ENDED, RDP_END_CLOSED, 0x3U, 1, 0, 1, 0, 0 },
	{ "other-connection", SESSION_CARD_ENDED, RDP_END_CLOSED, 0x5U, 1, 0, 1, 0, 0 },
	{ "shutting-down", SESSION_CARD_ENDED, RDP_END_CLOSED, 0x19U, 1, 0, 1, 0, 0 },
	{ "store-error", SESSION_CARD_ENDED, RDP_END_NONE, 0U, 0, 0, 0, EACCES, 0 },
};
#define SCENES (sizeof(scenes) / sizeof(scenes[0]))

/* The text, widgets, canvas and style the cards are drawn with, and the frame's pixels. */
static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static uint32_t pixels[640 * 640];

/* The computer of the cards, the folder of the pictures and the checks that failed. */
static struct rdp_host_entry target;
static const char *out_dir;
static int failures;

static void check(int ok, const char *what, const char *detail);
static void write_catalogs(const char *directory);
static void write_picture(const char *name, int width, int height);
static void check_card(const struct session_view *view, int width, int height, const char *name);
static void scene_show(struct session_view *view, const struct scene *scene, uint64_t now);
static enum session_action draw(struct session_view *view, int width, int height, uint64_t now);
static void test_pictures(const char *catalogs);
static const struct scene *scene_named(const char *name);
static void test_keys(void);
static enum session_action press(struct session_view *view, uint32_t key, uint64_t now);
static enum session_action click(struct session_view *view, int x, int y, uint64_t now);
static void test_widgets(void);
static int bytes_all_zero(const void *ptr, size_t len);
static void test_session_window_policy(void);

/*
 * The host has no compositor: the light appearance.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

/* The stand-in window and session of the password tests: only their addresses are used. */
static char sw_win_storage;
static char sw_sess_storage;

/* The sessions started, the end the next session reports, the password given and whether the picture came. */
static unsigned sw_session_starts;
static struct rdp_app_end sw_next_end;
static char sw_last_start_password[128];
static int sw_frame_ready;

/*
 * Stands in for a new window.
 */
struct kl_window *
kl_app_window_create(
	struct kl_app *app,
	const struct kl_window_options *options)
{
	(void)app;
	(void)options;
	return (struct kl_window *)(void *)&sw_win_storage;
}

/*
 * Stands in: nothing is closed.
 */
void
kl_window_close(
	struct kl_window *window)
{
	(void)window;
}

/*
 * Stands in: the size does not change.
 */
int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	(void)window;
	(void)width;
	(void)height;
	return 0;
}

/*
 * Stands in: nothing is shown.
 */
int
kl_window_present(
	struct kl_window *window,
	const uint32_t *pixels_in,
	size_t stride)
{
	(void)window;
	(void)pixels_in;
	(void)stride;
	return 0;
}

/*
 * Stands in: nothing is shown.
 */
int
kl_window_present_parts(
	struct kl_window *window,
	const uint32_t *pixels_in,
	size_t stride,
	const struct kl_rect *parts,
	unsigned count)
{
	(void)window;
	(void)pixels_in;
	(void)stride;
	(void)parts;
	(void)count;
	return 0;
}

/*
 * Stands in: text input is not looked at.
 */
void
kl_window_text_input(
	struct kl_window *window,
	int enabled)
{
	(void)window;
	(void)enabled;
}

/*
 * Stands in: the widgets take no window input.
 */
int
kl_ui_window_input(
	struct kl_ui *u,
	const struct kl_window_event *event)
{
	(void)u;
	(void)event;
	return 0;
}

/*
 * Stands in: no text input is under way.
 */
void
kl_ui_window_text(
	struct kl_ui *u,
	struct kl_window *window)
{
	(void)u;
	(void)window;
}

/*
 * Stands in: no computer has a known certificate.
 */
int
rdp_store_known_load(
	const char *folder,
	const char *host,
	uint16_t port,
	char *fingerprint,
	size_t size)
{
	(void)folder;
	(void)host;
	(void)port;
	if (size > 0U)
		fingerprint[0] = '\0';

	/* No fingerprint. */
	return 0;
}

/*
 * Stands in: nothing is kept.
 */
int
rdp_store_known_save(
	const char *folder,
	const char *host,
	uint16_t port,
	const char *fingerprint)
{
	(void)folder;
	(void)host;
	(void)port;
	(void)fingerprint;
	return 0;
}

/*
 * Stands in: full screen is not looked at.
 */
void
kl_window_set_fullscreen(
	struct kl_window *window,
	int fullscreen)
{
	(void)window;
	(void)fullscreen;
}

/*
 * Stands in: the window is not full screen.
 */
int
kl_window_fullscreen(
	const struct kl_window *window)
{
	(void)window;
	return 0;
}

/*
 * Stands in: the menu is not looked at.
 */
int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	(void)window;
	(void)entries;
	(void)count;
	return 0;
}

/*
 * Stands in: the action's state is not looked at.
 */
int
kl_window_set_action_state(
	struct kl_window *window,
	uint32_t action,
	unsigned state)
{
	(void)window;
	(void)action;
	(void)state;
	return 0;
}

/*
 * Stands in: no key is replaced.
 */
unsigned
rdp_key_substitute(
	uint32_t evdev_code,
	int ctrl,
	int alt,
	int shift,
	struct rdp_key_step steps[RDP_KEY_STEPS_MAX])
{
	(void)evdev_code;
	(void)ctrl;
	(void)alt;
	(void)shift;
	(void)steps;
	return 0U;
}

/*
 * Stands in: no key has a scancode.
 */
int
rdp_evdev_to_scancode(
	uint32_t evdev_code,
	uint16_t *scancode,
	uint16_t *flags)
{
	(void)evdev_code;
	*scancode = 0U;
	*flags = 0U;
	return 0;
}

/*
 * Stands in for a new session and records the password given.
 */
int
rdp_app_session_start(
	struct kl_app *app,
	struct kl_window *window,
	const struct rdp_app_target *t,
	struct rdp_app_session **out)
{
	(void)app;
	(void)window;
	sw_session_starts++;
	(void)snprintf(sw_last_start_password, sizeof(sw_last_start_password), "%s", t->password);
	*out = (struct rdp_app_session *)(void *)&sw_sess_storage;
	return 0;
}

/*
 * Stands in: nothing to stop.
 */
void
rdp_app_session_stop(
	struct rdp_app_session *session)
{
	(void)session;
}

/*
 * Stands in: nothing to cancel.
 */
void
rdp_app_session_cancel(
	struct rdp_app_session *session)
{
	(void)session;
}

/*
 * Answers with the end the test set.
 */
int
rdp_app_session_end(
	struct rdp_app_session *session,
	struct rdp_app_end *end)
{
	(void)session;
	*end = sw_next_end;
	return 1;
}

/*
 * Stands in: the connection is not reported.
 */
int
rdp_app_session_connected(
	struct rdp_app_session *session)
{
	(void)session;
	return 0;
}

/*
 * Stands in: no key is sent.
 */
void
rdp_app_session_send_key(
	struct rdp_app_session *session,
	uint16_t scancode,
	uint16_t flags)
{
	(void)session;
	(void)scancode;
	(void)flags;
}

/*
 * Stands in: the pointer is not sent.
 */
void
rdp_app_session_send_mouse(
	struct rdp_app_session *session,
	uint16_t flags,
	uint16_t x,
	uint16_t y)
{
	(void)session;
	(void)flags;
	(void)x;
	(void)y;
}

/*
 * Stands in: no size is asked.
 */
void
rdp_app_session_request_resize(
	struct rdp_app_session *session,
	uint32_t width,
	uint32_t height)
{
	(void)session;
	(void)width;
	(void)height;
}

/*
 * Stands in: no picture is taken.
 */
int
rdp_app_session_take_frame(
	struct rdp_app_session *session,
	uint32_t *dst,
	uint32_t width,
	uint32_t height,
	int whole,
	struct kl_rect *part)
{
	(void)session;
	(void)dst;
	(void)width;
	(void)height;
	(void)whole;
	(void)part;
	return RDP_APP_FRAME_NONE;
}

/*
 * Answers whether the test's picture has come, and its size.
 */
int
rdp_app_session_frame_size(
	struct rdp_app_session *session,
	uint32_t *width,
	uint32_t *height)
{
	(void)session;
	if (width != NULL)
		*width = 640U;

	/* And its height. */
	if (height != NULL)
		*height = 480U;

	/* The frame's size, and whether it has come. */
	return sw_frame_ready;
}

/*
 * The clipboard of the desktop and of the session, which these cases do not use.
 */
int
kl_window_post(
	struct kl_window *window,
	uint32_t code,
	void *data)
{
	(void)window;
	(void)code;
	(void)data;
	return 0;
}

/*
 * Stands in: the window holds no text of its own.
 */
int
kl_window_selection_own(
	const struct kl_window *window,
	unsigned which)
{
	(void)window;
	(void)which;
	return 0;
}

/*
 * Stands in: the clipboard holds no text.
 */
int
kl_window_can_paste(
	const struct kl_window *window)
{
	(void)window;
	return 0;
}

/*
 * Stands in: nothing is kept.
 */
int
kl_window_copy_items(
	struct kl_window *window,
	const struct kl_drag_data *items,
	size_t count,
	unsigned flags)
{
	(void)window;
	(void)items;
	(void)count;
	(void)flags;
	return 0;
}

/*
 * Stands in: there is nothing to read.
 */
int
kl_window_paste_start(
	struct kl_window *window,
	unsigned selection,
	const char *type,
	size_t limit,
	int32_t *number)
{
	(void)window;
	(void)selection;
	(void)type;
	(void)limit;
	(void)number;
	return ENOENT;
}

/*
 * Stands in: there is nothing read.
 */
int
kl_window_paste_data(
	const struct kl_window *window,
	int32_t number,
	const void **data,
	size_t *length)
{
	(void)window;
	(void)number;
	(void)data;
	(void)length;
	return ENOENT;
}

/*
 * Stands in: nothing to let go.
 */
void
kl_window_paste_end(
	struct kl_window *window,
	int32_t number)
{
	(void)window;
	(void)number;
}

/*
 * Stands in: the server is not told.
 */
void
rdp_app_session_clip_offer(
	struct rdp_app_session *session,
	int has_text)
{
	(void)session;
	(void)has_text;
}

/*
 * Stands in: the server's clipboard brought nothing.
 */
unsigned
rdp_app_session_clip_take(
	struct rdp_app_session *session,
	char **text,
	size_t *len)
{
	(void)session;
	*text = NULL;
	*len = 0U;
	return 0U;
}

/*
 * Stands in: nothing is given.
 */
void
rdp_app_session_clip_give(
	struct rdp_app_session *session,
	const char *text,
	size_t len)
{
	(void)session;
	(void)text;
	(void)len;
}

#include "userland/desktop/rdp/session-window.c"

/*
 * Draws the pictures and runs the checks.
 */
int
main(
	int argc,
	char **argv)
{
	char catalogs[1024];
	int error;

	/* The pictures' folder and the two fonts. */
	if (argc != 4) {
		fprintf(stderr, "usage: rdp-session-view-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}

	/* The catalogs of the other languages. */
	out_dir = argv[1];
	(void)snprintf(catalogs, sizeof(catalogs), "%s/tr", out_dir);
	write_catalogs(catalogs);

	/* The text, widgets and style the cards are drawn with, and the computer. */
	error = kl_text_open(&text, argv[2], argv[3]);
	assert(error == 0);
	ui = kl_ui_create();
	assert(ui != NULL);
	style.text = &text;
	style.theme = kl_theme_default();
	style.glass = 0;
	error = rdp_hosts_parse_target("awe@desk.example:3390", 3389U, &target);
	assert(error == 0);

	/* The cards as pictures, then the keys, the clicks and the password. */
	test_pictures(catalogs);
	test_keys();
	test_widgets();
	test_session_window_policy();

	/* Let go of what was made. */
	kl_canvas_release(&canvas);
	kl_ui_destroy(ui);
	kl_text_close(&text);
	if (failures != 0) {
		printf("rdp-session-view: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("rdp-session-view: PASS\n");
	return 0;
}

/* Records a check that did not hold. */
static void
check(
	int ok,
	const char *what,
	const char *detail)
{
	if (ok)
		return;

	/* Say which check it was. */
	printf("FAIL: %s: %s\n", what, detail);
	failures++;
}

/* Writes the Japanese catalog and a long one, DIRECTORY/LANGUAGE/rdp.tr. */
static void
write_catalogs(
	const char *directory)
{
	char path[2048];
	FILE *file;
	size_t index;
	size_t language;
	static const char *const names[] = { "ja", "xx" };

	/* A folder for each language, each with its catalog. */
	(void)mkdir(directory, 0700);
	for (language = 0; language < 2; language++) {
		(void)snprintf(path, sizeof(path), "%s/%s", directory, names[language]);
		(void)mkdir(path, 0700);
		(void)snprintf(path, sizeof(path), "%s/%s/rdp.tr", directory, names[language]);
		file = fopen(path, "w");
		assert(file != NULL);
		for (index = 0; index < TEXTS; index++) {
			if (language == 0) {
				fprintf(file, "msg\t%s\t%s\n", texts[index][0], texts[index][1]);
			} else {
				fprintf(file, "msg\t%s\t%s Überlangewortzusammensetzungohnejedeleerstelle %s\n",
				    texts[index][0], texts[index][0], texts[index][0]);
			}
		}

		assert(fclose(file) == 0);
	}
}

/* Writes the canvas as a PPM picture. */
static void
write_picture(
	const char *name,
	int width,
	int height)
{
	char path[2048];
	FILE *file;
	uint32_t pixel;
	int x;
	int y;

	/* The size line, then the pixels as red, green and blue. */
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
check_card(
	const struct session_view *view,
	int width,
	int height,
	const char *name)
{
	const struct kl_rect *panel;
	uint32_t ground;
	uint32_t pixel;
	int outside;
	int margin;
	int x;
	int y;

	/* The card inside the window's width. */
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

			/* Inside the card: the margins must be ground. */
			if (y >= panel->y + 16 && y < panel->y + panel->height - 16 &&
			    (x < panel->x + 8 || x >= panel->x + panel->width - 8) && pixel != ground)
				margin++;
			if (x >= panel->x + 16 && x < panel->x + panel->width - 16 &&
			    (y < panel->y + 8 || y >= panel->y + panel->height - 8) && y < height && pixel != ground)
				margin++;
		}
	}

	/* Report what was outside and in the margins. */
	check(outside == 0, "nothing outside the card", name);
	check(margin == 0, "nothing in the card's margins", name);
}

/* Sets a view up for a scene and shows it at now. */
static void
scene_show(
	struct session_view *view,
	const struct scene *scene,
	uint64_t now)
{
	static struct rdp_host_entry shown;
	static const char *const old_print = "3f9a21c477e05b1d90ac4e62d81307bfa65c12e98d40f37b6620c95e1ba874d1";
	static const char *const new_print = "c07e88b24f16a93d111122223333444455556666777788889999aaaa50e72b9c";

	/* The scene's computer, without a user when the scene asks. */
	shown = target;
	if (scene->no_user)
		shown.user[0] = '\0';

	/* The end the card shows. */
	memset(view, 0, sizeof(*view));
	view->target = &shown;
	view->end.reason = scene->reason;
	view->end.error_info = scene->error_info;
	view->end.credentials_sent = scene->credentials_sent;
	view->refused = scene->refused;
	view->connected = scene->connected;
	view->store_error = scene->store_error;
	if (scene->card == SESSION_CARD_CERT_NEW)
		(void)snprintf(view->end.fingerprint, sizeof(view->end.fingerprint), "%s", old_print);

	/* A changed certificate shows the fingerprint before and after. */
	if (scene->card == SESSION_CARD_CERT_CHANGED) {
		(void)snprintf(view->known, sizeof(view->known), "%s", old_print);
		(void)snprintf(view->end.fingerprint, sizeof(view->end.fingerprint), "%s", new_print);
	}

	/* Fresh widgets, and the card shown. */
	kl_ui_destroy(ui);
	ui = kl_ui_create();
	assert(ui != NULL);
	session_view_show(view, ui, scene->card, now);
}

/* Draws one frame at a size. */
static enum session_action
draw(
	struct session_view *view,
	int width,
	int height,
	uint64_t now)
{
	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, (size_t)width, width, height) == 0);
	style.canvas = &canvas;
	return session_view_draw(view, ui, &style, width, height, now);
}

/* Every card in every language and size. */
static void
test_pictures(
	const char *catalogs)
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

	/* Every language, at every size. */
	for (language = 0; language < 3; language++) {
		if (language == 0) {
			kl_tr_close();
		} else {
			assert(kl_tr_open_directory(catalogs, "rdp", languages[language]) == 0);
			assert(strcmp(kl_tr("Password"), "Password") != 0);
		}

		/* Both window sizes. */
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

				/* Keep the picture to look at. */
				write_picture(name, width, height);
			}
		}
	}

	/* Back to English. */
	kl_tr_close();
}

/* The scene of a name. */
static const struct scene *
scene_named(
	const char *name)
{
	size_t index;
	int compared;

	/* Look the name up; every name asked for is in the table. */
	for (index = 0; index < SCENES; index++) {
		compared = strcmp(scenes[index].name, name);
		if (compared == 0)
			return &scenes[index];
	}

	/* Not found: a mistake of the test. */
	assert(0);
	return NULL;
}

/* What the keys choose on their own, and which of them the widgets may see. */
static void
test_keys(
	void)
{
	struct session_view view;
	uint64_t shown;

	/* A changed certificate: Enter does not connect, and no key works at first. */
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

	/* A new certificate: Enter remembers it. */
	scene_show(&view, scene_named("cert-new"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_TRUST, "Enter remembers", "new");
	check(session_view_key(&view, KL_KEY_ESC, 0, shown + GUARD) == SESSION_ACTION_CLOSE, "Esc closes", "new");
	check(session_view_key(&view, KL_KEY_ENTER, 1, shown + GUARD) == SESSION_ACTION_NONE, "no repeated Enter", "new");
	check(session_view_key(&view, 30U, 0, shown + GUARD) == SESSION_ACTION_NONE, "a letter chooses nothing", "new");

	/* Enter cancels a connection and retries an ended one. */
	scene_show(&view, scene_named("connecting"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_CLOSE, "Enter cancels", "connecting");
	scene_show(&view, scene_named("refused"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_RETRY, "Enter retries", "ended");

	/* On the sign-in card Enter is the field's. */
	scene_show(&view, scene_named("sign-in"), shown);
	check(session_view_key(&view, KL_KEY_ENTER, 0, shown + GUARD) == SESSION_ACTION_NONE, "sign-in Enter is the field's", "sign-in");
	check(session_view_holds(&view, KL_KEY_ENTER, 0, shown + GUARD) == 0, "sign-in Enter reaches the field", "sign-in");
	check(session_view_holds(&view, KL_KEY_ENTER, 1, shown + GUARD) == 1, "sign-in repeated Enter held", "sign-in");
	check(session_view_holds(&view, KL_KEY_ESC, 0, shown + GUARD) == 1, "Esc is the view's", "sign-in");
}

/* Presses a key into the widgets and draws the frame that answers it. */
static enum session_action
press(
	struct session_view *view,
	uint32_t key,
	uint64_t now)
{
	(void)kl_ui_key(ui, key, 1, 0U);
	(void)kl_ui_key(ui, key, 0, 0U);
	return draw(view, 640, 420, now);
}

/* Clicks a point and draws the frame that answers it. */
static enum session_action
click(
	struct session_view *view,
	int x,
	int y,
	uint64_t now)
{
	(void)kl_ui_pointer_motion(ui, x, y);
	(void)kl_ui_pointer_button(ui, 1, now);
	(void)kl_ui_pointer_button(ui, 0, now);
	return draw(view, 640, 420, now);
}

/* The fields, the focused button and clicks. */
static void
test_widgets(
	void)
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

	/* The cards are shown at 5 s; later is after the guard. */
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

	/* No byte of the field is left. */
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

	/* The button at the bottom right. */
	x = view.panel.x + view.panel.width - PADDING - 10;
	y = view.panel.y + view.panel.height - PADDING - 10;
	check(click(&view, x, y, shown + 1000U) == SESSION_ACTION_NONE, "no click within 500 ms", "changed");
	check(click(&view, x, y, later) == SESSION_ACTION_CLOSE, "Do Not Connect clicked", "changed");
	left_width = kl_button_width(&style, "Remember the New Certificate and Connect");
	if (left_width + BUTTON_GAP + right_width > view.panel.width - 2 * PADDING)
		y -= style.theme->control_height + BUTTON_GAP;
	else
		x -= right_width + BUTTON_GAP;

	/* The other button, left of it or above it. */
	check(click(&view, x, y, later + 1000000U) == SESSION_ACTION_TRUST, "Remember the New Certificate clicked", "changed");
}

/* Answers whether every byte is zero. */
static int
bytes_all_zero(
	const void *ptr,
	size_t len)
{
	const unsigned char *p;
	size_t i;

	/* Look for a byte that is not zero. */
	p = (const unsigned char *)ptr;
	for (i = 0U; i < len; i++) {
		if (p[i] != 0U)
			return 0;
	}

	/* Every byte is zero. */
	return 1;
}

/* Verifies that session-window wipes password and routes Try Again to SIGN_IN on all non-cert ends. */
static void
test_session_window_policy(
	void)
{
	static const struct {
		const char *name;
		enum rdp_end_reason reason;
		uint32_t code;
		int sent;
	} cases[] = {
		{ "ACCOUNT expired", RDP_END_ACCOUNT, 0xC0000071U, 0 },
		{ "ACCOUNT locked", RDP_END_ACCOUNT, 0xC0000234U, 0 },
		{ "DENIED", RDP_END_DENIED, 5U, 1 },
		{ "OLD_SECURITY", RDP_END_OLD_SECURITY, 4U, 0 },
		{ "NOT_GENUINE unsent", RDP_END_NOT_GENUINE, 0U, 0 },
		{ "NOT_GENUINE sent", RDP_END_NOT_GENUINE, 1U, 1 },
		{ "LICENSE", RDP_END_LICENSE, 0x100U, 1 },
		{ "GRAPHICS", RDP_END_GRAPHICS, 0U, 1 },
	};
	struct rdp_app app;
	struct rdp_host_entry entry;
	struct rdp_session_window *w;
	unsigned starts_before;
	size_t i;

	/* Each end of the list on a window of its own. */
	memset(&app, 0, sizeof(app));
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		entry = target;
		entry.width = 640U;
		entry.height = 480U;
		(void)snprintf(entry.password, sizeof(entry.password), "%s", "WindowSecret99");
		sw_session_starts = 0U;
		sw_frame_ready = 0;
		assert(rdp_session_window_open(&app, &entry) == 0);
		w = app.sessions[0];
		assert(w != NULL && w->session != NULL);
		memset(&sw_next_end, 0, sizeof(sw_next_end));
		sw_next_end.reason = cases[i].reason;
		sw_next_end.error_info = cases[i].code;
		sw_next_end.credentials_sent = cases[i].sent;
		rdp_session_window_post(&app, RDP_APP_POST_END, w->session);

		/* The card shows the end, and the password is gone. */
		check(w->view.card == SESSION_CARD_ENDED, "ended card shown", cases[i].name);
		check(bytes_all_zero(w->target.password, sizeof(w->target.password)) == 1,
		      "window password wiped", cases[i].name);
		check(bytes_all_zero(w->view.password.text, sizeof(w->view.password.text)) == 1 &&
		      w->view.password.length == 0U,
		      "view password wiped", cases[i].name);

		/* Pressing Try Again must go to SIGN_IN and must NOT silently reconnect. */
		starts_before = sw_session_starts;
		session_act(w, SESSION_ACTION_RETRY);
		check(sw_session_starts == starts_before, "Try Again does not reconnect silently", cases[i].name);
		check(w->view.card == SESSION_CARD_SIGN_IN, "Try Again opens SIGN_IN card", cases[i].name);
		check(w->view.refused == 0, "Try Again clears refused flag", cases[i].name);
		session_close(w);
		check(app.sessions[0] == NULL, "window freed on close", cases[i].name);
	}

	/* CERT_UNKNOWN preserves password until Trust reconnects, then wipes immediately. */
	entry = target;
	entry.width = 640U;
	entry.height = 480U;
	(void)snprintf(entry.password, sizeof(entry.password), "%s", "WindowSecret99");
	sw_session_starts = 0U;
	sw_last_start_password[0] = '\0';
	assert(rdp_session_window_open(&app, &entry) == 0);
	w = app.sessions[0];
	memset(&sw_next_end, 0, sizeof(sw_next_end));
	sw_next_end.reason = RDP_END_CERT_UNKNOWN;
	(void)snprintf(sw_next_end.fingerprint, sizeof(sw_next_end.fingerprint),
		       "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	rdp_session_window_post(&app, RDP_APP_POST_END, w->session);
	check(w->view.card == SESSION_CARD_CERT_NEW, "CERT_UNKNOWN shows cert card", "cert-trust");
	check(strcmp(w->target.password, "WindowSecret99") == 0, "CERT_UNKNOWN retains password until user decides", "cert-trust");
	sw_last_start_password[0] = '\0';
	session_act(w, SESSION_ACTION_TRUST);
	check(strcmp(sw_last_start_password, "WindowSecret99") == 0, "Trust passes password to new session", "cert-trust");
	check(bytes_all_zero(w->target.password, sizeof(w->target.password)) == 1,
	      "Trust wipes window password once handed off", "cert-trust");
	memset(&sw_next_end, 0, sizeof(sw_next_end));
	sw_next_end.reason = RDP_END_CANCELLED;
	rdp_session_window_post(&app, RDP_APP_POST_END, w->session);
	check(app.sessions[0] == NULL, "window freed after cancel", "cert-trust");

	/* Receiving the first frame also wipes the window password immediately. */
	entry = target;
	entry.width = 640U;
	entry.height = 480U;
	(void)snprintf(entry.password, sizeof(entry.password), "%s", "WindowSecret99");
	sw_frame_ready = 1;
	assert(rdp_session_window_open(&app, &entry) == 0);
	w = app.sessions[0];
	rdp_session_window_post(&app, RDP_APP_POST_FRAME, w->session);
	check(w->picture == 1, "first frame switches to picture", "frame-wipe");
	check(bytes_all_zero(w->target.password, sizeof(w->target.password)) == 1,
	      "first frame wipes window password", "frame-wipe");
	memset(&sw_next_end, 0, sizeof(sw_next_end));
	sw_next_end.reason = RDP_END_CANCELLED;
	rdp_session_window_post(&app, RDP_APP_POST_END, w->session);
	check(app.sessions[0] == NULL, "window freed after frame test", "frame-wipe");
	OPENSSL_cleanse(sw_last_start_password, sizeof(sw_last_start_password));
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of what Mail shows in another language: its view, main, store
 * and libkeiland's catalogs, drawn without a compositor.  The words drawn
 * and the buttons are noted as they are drawn.  It uses the window and the
 * stubs of tests/mailer-panes-host-test.c.
 *
 *   1. In Japanese no screen draws an English sentence or word of Mail's
 *      (the left column, the list, the reading page, the compose page, the
 *      page of a new account, the account's form, the questions, the Outbox).
 *   2. A folder of the user's and a subject are drawn as they are.
 *   3. The dates of a message in the five languages.
 *   4. Back in English every word is the word it was.
 *   5. What failed with a server, in words.
 *   6. In German every button holds its words and no two overlap.
 *
 *     mailer-words-host-test FONT FALLBACK HOME_DIR
 *
 * Run from the tree's top, so that the catalogs are found.  The last line is
 * "mailer-words-host-test: PASS" or "mailer-words-host-test: FAIL (N)".
 */

#define MAILER_PANES_NO_MAIN
#include "tests/mailer-panes-host-test.c"

/* Where the catalogs are, from the tree's top. */
#define WORDS_CATALOGS		"userland/desktop/locale"

/* The most words and buttons one frame keeps. */
#define WORDS_MAX		2048
#define WORDS_BUTTONS_MAX	128

/* The window's height, and the account the tests use. */
#define WORDS_HEIGHT		740
#define WORDS_ACCOUNT		"0123456789abcdef0123456789abcdef"

/* The day the tests are run in: Wednesday 16 December 2026 12:00 UTC. */
#define WORDS_NOW		((time_t)1797422400)

/* One word a frame drew. */
struct words_drawn {
	char words[512];
};

/* One button a frame drew: its rectangle, the width its words need, and the words. */
struct words_button {
	struct kl_rect rect;
	int need;
	char label[128];
};

/* An account of the resident being built by hand. */
struct words_sample {
	struct mr_view view;
	struct mb_folder folders[12];
	struct mr_line lines[8];
	struct mr_send sends[4];
};

int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __real_kl_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_button(struct kl_ui *ui, const struct kl_style *style, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags);

/* The words and buttons of the last frame. */
static struct words_drawn words_frame[WORDS_MAX];
static size_t words_count;
static struct words_button words_buttons[WORDS_BUTTONS_MAX];
static size_t words_button_count;

/* The words of every scene drawn since the record was emptied, for English. */
static char words_record[256 * 1024];
static size_t words_record_length;

/* What the checks of each scene look for. */
static int words_look_english;
static int words_look_buttons;

/*
 * The words Mail may draw in English in every language: names of products
 * and keys, and the name the form shows for an example.
 */
static const char *const words_names[] = {
	"Entra ID (Azure AD)", "Entra ID", "Outlook.com, Hotmail", "Google", "Gmail", "Apple Account", "iCloud Mail", "Cc", "OK", "Alex Example"
};

/* The dates the tests write, newest first: today, yesterday, this week, this year and last year. */
static const time_t words_dates[] = {
	(time_t)1797411900,	/* Wednesday 16 December 2026 09:05 */
	(time_t)1797359400,	/* Tuesday 15 December 2026 18:30 */
	(time_t)1797062400,	/* Saturday 12 December 2026 08:00 */
	(time_t)1772460420,	/* Monday 2 March 2026 14:07 */
	(time_t)1759708740	/* Sunday 5 October 2025 23:59 */
};

/* Those dates in each language: the short one and the long one. */
static const struct {
	const char *language;
	const char *short_text[5];
	const char *long_text[5];
} words_written[] = {
	{ "en",
	  { "09:05", "Yesterday", "Sat", "Mon 2 Mar", "5 Oct 2025" },
	  { "Wednesday, 16 December 2026 at 09:05", "Tuesday, 15 December 2026 at 18:30", "Saturday, 12 December 2026 at 08:00",
	    "Monday, 2 March 2026 at 14:07", "Sunday, 5 October 2025 at 23:59" } },
	{ "ja",
	  { "09:05", "昨日", "土", "3月2日 (月)", "2025年10月5日" },
	  { "2026年12月16日 水曜日 09:05", "2026年12月15日 火曜日 18:30", "2026年12月12日 土曜日 08:00",
	    "2026年3月2日 月曜日 14:07", "2025年10月5日 日曜日 23:59" } },
	{ "de",
	  { "09:05", "Gestern", "Sa", "Mo, 2. Mär", "5. Okt 2025" },
	  { "Mittwoch, 16. Dezember 2026 um 09:05", "Dienstag, 15. Dezember 2026 um 18:30", "Samstag, 12. Dezember 2026 um 08:00",
	    "Montag, 2. März 2026 um 14:07", "Sonntag, 5. Oktober 2025 um 23:59" } },
	{ "es",
	  { "09:05", "Ayer", "sáb", "lun, 2 mar", "5 oct 2025" },
	  { "miércoles, 16 de diciembre de 2026, 09:05", "martes, 15 de diciembre de 2026, 18:30", "sábado, 12 de diciembre de 2026, 08:00",
	    "lunes, 2 de marzo de 2026, 14:07", "domingo, 5 de octubre de 2025, 23:59" } },
	{ "fr",
	  { "09:05", "Hier", "sam", "lun 2 mars", "5 oct. 2025" },
	  { "mercredi 16 décembre 2026 à 09:05", "mardi 15 décembre 2026 à 18:30", "samedi 12 décembre 2026 à 08:00",
	    "lundi 2 mars 2026 à 14:07", "dimanche 5 octobre 2025 à 23:59" } },
	{ "zh",
	  { "09:05", "昨天", "周六", "3月2日 周一", "2025年10月5日" },
	  { "2026年12月16日 星期三 09:05", "2026年12月15日 星期二 18:30", "2026年12月12日 星期六 08:00",
	    "2026年3月2日 星期一 14:07", "2025年10月5日 星期日 23:59" } }
};

/* Times and the days they are named by, from another time in a time zone. */
static const struct {
	const char *zone;
	time_t when;
	time_t now;
	const char *words;
	const char *what;
} words_days[] = {
	{ "UTC0", (time_t)1798761540, (time_t)1798761600, "Yesterday", "31 December on 1 January" },
	{ "UTC0", (time_t)1798675200, (time_t)1798847940, "Yesterday", "31 December, its first minute, late on 1 January" },
	{ "UTC0", (time_t)1798675140, (time_t)1798761600, "Wed", "30 December on 1 January" },
	{ "UTC0", (time_t)1767182400, (time_t)1798804800, "31 Dec 2025", "31 December of the year before on 1 January" },
	{ "UTC0", (time_t)1735646400, (time_t)1735732800, "Yesterday", "31 December of a leap year" },
	{ "UTC0", (time_t)1709208000, (time_t)1709294400, "Yesterday", "29 February on 1 March" },
	{ "UTC0", (time_t)1709121600, (time_t)1709294400, "Wed", "28 February of a leap year on 1 March" },
	{ "UTC0", (time_t)1772280000, (time_t)1772366400, "Yesterday", "28 February on 1 March" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774654200, (time_t)1774819800, "Yesterday", "the day before a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774737000, (time_t)1775168100, "Sat", "six days ago over a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1774737000, (time_t)1775254500, "Sat 28 Mar", "a week ago over a day of 23 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792879800, (time_t)1792968600, "00:10", "the two ends of a day of 25 hours" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792879800, (time_t)1792969500, "Yesterday", "a day of 25 hours, the day after" },
	{ "CET-1CEST,M3.5.0,M10.5.0/3", (time_t)1792878600, (time_t)1792969500, "Sat", "two days ago over a day of 25 hours" },
	{ "UTC0", (time_t)1792843200, (time_t)1792760400, "Sat 24 Oct", "tomorrow" }
};

/* What failed, and why, in Japanese. */
static const struct {
	enum ml_failed_what what;
	int error;
	const char *said;
	const char *words;
} words_failures[] = {
	{ ML_FAILED_LOST, ECONNREFUSED, "", "mail.example.jp との接続が切れました: サーバーが接続を拒否しました" },
	{ ML_FAILED_ADD, ENOSPC, "Mail has as many accounts as it can keep", "mail.example.jp を追加できません: アカウントの数が上限です" },
	{ ML_FAILED_SIGN_IN, EACCES, "", "mail.example.jp にサインインできません: サーバーがユーザー名かパスワードを拒否しました" },
	{ ML_FAILED_MARK, EPIPE, "", "mail.example.jp でメールを開封済みにできません: サーバーが接続を閉じました" },
	{ ML_FAILED_MOVE, ECONNRESET, "", "mail.example.jp でメールを移動できません: サーバーが接続を閉じました" },
	{ ML_FAILED_DELETE, ETIMEDOUT, "", "mail.example.jp でメールを削除できません: サーバーから時間内に応答がありません" },
	{ ML_FAILED_FOLDERS, EPROTONOSUPPORT, "", "mail.example.jp のフォルダを読めません: TLS を準備できません" },
	{ ML_FAILED_SEND, EINVAL, "the receivers are not written right", "mail.example.jp から送信できません: 宛先の書き方が正しくありません" },
	{ ML_FAILED_GET, ENOENT, "", "mail.example.jp からメールを受信できません: サーバーが見つかりません" },
	{ ML_FAILED_GET_LARGE, ENETUNREACH, "", "mail.example.jp から大きなメールを受信できません: ネットワークからサーバーに届きません" },
	{ ML_FAILED_GET, EHOSTUNREACH, "", "mail.example.jp からメールを受信できません: ネットワークからサーバーに届きません" },
	{ ML_FAILED_GET, ML_ERROR_NO_TLS, "", "mail.example.jp からメールを受信できません: サーバーが TLS に対応していないため、パスワードを送りませんでした" },
	{ ML_FAILED_SEND, ML_ERROR_NO_TLS, "the server does not offer TLS (STARTTLS)", "mail.example.jp から送信できません: サーバーが TLS に対応していないため、パスワードを送りませんでした" },
	{ ML_FAILED_GET, EPROTO, "handshake: failed (SSL error 5)", "mail.example.jp からメールを受信できません: TLS の接続を確立できません（failed (SSL error 5)）" },
	{ ML_FAILED_SEND, EPROTO, "454 TLS not available", "mail.example.jp から送信できません: 454 TLS not available" },
	{ ML_FAILED_SIGN_IN, EPROTO, "the server turned the connection away: * BYE Too many connections", "mail.example.jp にサインインできません: サーバーが接続を受け付けませんでした（* BYE Too many connections）" },
	{ ML_FAILED_LOST, EPIPE, "the server ended the session:  Autologout; idle for too long", "mail.example.jp との接続が切れました: サーバーがセッションを終了しました（Autologout; idle for too long）" },
	{ ML_FAILED_GET, EPROTONOSUPPORT, "cannot set up TLS", "mail.example.jp からメールを受信できません: TLS を準備できません" },
	{ ML_FAILED_GET, EIO, "", "mail.example.jp からメールを受信できません: 失敗しました（5）" },
	{ ML_FAILED_SIGN_IN, ML_ERROR_UNTRUSTED, "self signed certificate", "mail.example.jp にサインインできません: 証明書を信頼できません（self signed certificate）" },
	{ ML_FAILED_SIGN_IN, EACCES, "NO [AUTHENTICATIONFAILED] Invalid credentials", "mail.example.jp にサインインできません: NO [AUTHENTICATIONFAILED] Invalid credentials" },
	{ ML_FAILED_UNREAD, EIO, "", "保存したパスワードを読めませんでした。もう一度試します。" },
	{ ML_FAILED_MISSING, ENOENT, "", "パスワードが保存されていません。「アカウントを編集」で入力してください。" },
	{ ML_FAILED_NOTHING, 0, "", "The words of the thread." }
};

static void words_note(const char *string, size_t length);
static int words_drew(const char *words);
static int words_part(const char *words);
static int words_english(const char *words);
static void words_language(const char *language);
static void words_scene(struct ml_window *mailer, const char *scene);
static void words_hand_store(void);
static void words_sample_start(struct words_sample *s, const char *stream);
static void words_sample_folder(struct words_sample *s, const char *stream, const char *name, enum mb_role role, long unread);
static void words_sample_message(struct words_sample *s, const char *key, const char *subject, long long date, unsigned marks);
static void words_sample_send(struct words_sample *s, const char *uuid, unsigned state, int unsure, const char *word);
static void words_sample_put(struct words_sample *s);
static void words_show(struct ml_window *mailer, const char *stream, long selected);
static void words_screens(struct ml_window *mailer);
static void words_questions(struct ml_window *mailer);
static void words_outbox(struct ml_window *mailer);
static void words_online(struct ml_window *mailer);
static void words_test_japanese(void);
static void words_test_names(void);
static void words_test_dates(void);
static void words_one_message(time_t date);
static void words_test_days(void);
static void words_test_moved(void);
static void words_test_failed(void);
static void words_test_back(void);
static void words_test_german(void);

/*
 * Runs the tests and prints the result.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The fonts and a home of its own. */
	if (argc != 4) {
		fprintf(stderr, "usage: %s FONT FALLBACK HOME_DIR\n", argv[0]);
		return 2;
	}
	error = setenv("HOME", argv[3], 1);
	if (error != 0)
		return 2;
	error = setenv("TZ", "UTC", 1);
	if (error != 0)
		return 2;
	tzset();

	/* The fonts, once. */
	error = kl_text_open(&test_font, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "cannot open the fonts: %d\n", error);
		return 2;
	}

	/* Each group. */
	words_test_japanese();
	words_test_names();
	words_test_dates();
	words_test_days();
	words_test_moved();
	words_test_back();
	words_test_failed();
	words_test_german();
	ml_store_release();
	kl_text_close(&test_font);

	/* The result. */
	printf("%u checks\n", test_checks);
	if (test_failures != 0U) {
		printf("mailer-words-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Every check held. */
	printf("mailer-words-host-test: PASS\n");
	return 0;
}

/*
 * Notes a word the view draws, then draws it.
 */
int
__wrap_kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	int drawn;

	/* The note, then the drawing. */
	words_note(string, length);
	drawn = __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);
	return drawn;
}

/*
 * Notes a word drawn cut to a width, then draws it.
 */
int
__wrap_kl_text_draw_fit(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	kl_color color)
{
	size_t length;
	int drawn;

	/* The note, then the drawing. */
	length = strlen(string);
	words_note(string, length);
	drawn = __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
	return drawn;
}

/*
 * Notes a button and the width its words need, then draws it.
 */
int
__wrap_kl_button(
	struct kl_ui *ui,
	const struct kl_style *style,
	uint32_t id,
	const struct kl_rect *rect,
	const char *label,
	unsigned flags)
{
	struct words_button *button;
	int pressed;

	/* The note of the button, then the button itself. */
	if (words_button_count < WORDS_BUTTONS_MAX) {
		button = &words_buttons[words_button_count];
		button->rect = *rect;
		button->need = kl_button_width(style, label);
		(void)snprintf(button->label, sizeof(button->label), "%s", label);
		words_button_count++;
	}
	pressed = __real_kl_button(ui, style, id, rect, label, flags);
	return pressed;
}

/* Keeps one word of the frame. */
static void
words_note(
	const char *string,
	size_t length)
{
	/* A word too long for the note is cut; an empty one is nothing. */
	if (length == 0U || words_count >= WORDS_MAX)
		return;
	if (length >= sizeof(words_frame[0].words))
		length = sizeof(words_frame[0].words) - 1U;
	memcpy(words_frame[words_count].words, string, length);
	words_frame[words_count].words[length] = '\0';
	words_count++;
}

/* Tells whether the last frame drew exactly these words. */
static int
words_drew(
	const char *words)
{
	size_t index;
	int differs;

	/* Each word of the frame. */
	for (index = 0; index < words_count; index++) {
		differs = strcmp(words_frame[index].words, words);
		if (differs == 0)
			return 1;
	}

	/* Not drawn. */
	return 0;
}

/* Tells whether the last frame drew words holding these. */
static int
words_part(
	const char *words)
{
	const char *found;
	size_t index;

	/* Each word of the frame. */
	for (index = 0; index < words_count; index++) {
		found = strstr(words_frame[index].words, words);
		if (found != NULL)
			return 1;
	}

	/* Not drawn. */
	return 0;
}

/*
 * Tells whether words are only English letters and marks, and no name of a
 * product.  One letter alone is the initial in a message's picture.
 */
static int
words_english(
	const char *words)
{
	const char *at;
	const char *found;
	size_t index;
	int letter;
	int differs;

	/* It begins with a letter. */
	letter = (words[0] >= 'A' && words[0] <= 'Z') || (words[0] >= 'a' && words[0] <= 'z');
	if (!letter || words[1] == '\0')
		return 0;

	/* Then letters, spaces and marks only. */
	for (at = words; *at != '\0'; at++) {
		letter = (*at >= 'A' && *at <= 'Z') || (*at >= 'a' && *at <= 'z');
		found = strchr(" ,.'?!-", *at);
		if (!letter && found == NULL)
			return 0;
	}

	/* A product's name is the same in every language. */
	for (index = 0; index < sizeof(words_names) / sizeof(words_names[0]); index++) {
		differs = strcmp(words, words_names[index]);
		if (differs == 0)
			return 0;
	}

	/* English. */
	return 1;
}

/* Takes the catalogs of a language, and writes the dates in it. */
static void
words_language(
	const char *language)
{
	int error;
	int differs;

	/* The catalogs; English needs none. */
	error = kl_tr_open_directory(WORDS_CATALOGS, "mailer", language);
	differs = strcmp(language, "en");
	if (differs != 0)
		check("catalog opened", error == 0);
	ml_store_words(WORDS_NOW);
}

/* Draws a frame of a scene, then checks it and records its words. */
static void
words_scene(
	struct ml_window *mailer,
	const char *scene)
{
	const struct words_button *button;
	const struct words_button *other;
	size_t index;
	size_t next;
	int english;
	int apart;
	int mark;
	int wrote;

	/* A whole frame. */
	words_count = 0;
	words_button_count = 0;
	mailer->dirty = 1;
	harness_draw(mailer);

	/* Its words, kept for the comparison with English. */
	wrote = snprintf(words_record + words_record_length, sizeof(words_record) - words_record_length, "[%s]\n", scene);
	words_record_length += (size_t)wrote;
	for (index = 0; index < words_count; index++) {
		wrote = snprintf(words_record + words_record_length, sizeof(words_record) - words_record_length, "%s\n", words_frame[index].words);
		if (words_record_length + (size_t)wrote >= sizeof(words_record))
			break;
		words_record_length += (size_t)wrote;
	}

	/* No English word in another language. */
	if (words_look_english) {
		for (index = 0; index < words_count; index++) {
			english = words_english(words_frame[index].words);
			if (english) {
				printf("  %s: English \"%s\"\n", scene, words_frame[index].words);
				check("no English drawn", 0);
			}
		}
	}

	/* Every button holds its words, and no two overlap. */
	if (words_look_buttons) {
		for (index = 0; index < words_button_count; index++) {
			button = &words_buttons[index];
			mark = strcmp(button->label, "x");
			if (mark != 0 && button->need > button->rect.width) {
				printf("  %s: \"%s\" needs %d of %d\n", scene, button->label, button->need, button->rect.width);
				check("button holds its words", 0);
			}
			for (next = index + 1U; next < words_button_count; next++) {
				other = &words_buttons[next];
				apart = button->rect.x + button->rect.width <= other->rect.x ||
				    other->rect.x + other->rect.width <= button->rect.x ||
				    button->rect.y + button->rect.height <= other->rect.y ||
				    other->rect.y + other->rect.height <= button->rect.y;
				if (!apart) {
					printf("  %s: \"%s\" overlaps \"%s\"\n", scene, button->label, other->label);
					check("buttons apart", 0);
				}
			}
		}
	}
}

/* Seeds an account by hand whose words are Japanese, with one message and one code. */
static void
words_hand_store(void)
{
	struct ml_account_config account;
	struct ml_message message;

	/* An empty store. */
	ml_store_release();

	/* The account. */
	memset(&account, 0, sizeof(account));
	(void)snprintf(account.name, sizeof(account.name), "個人");
	(void)snprintf(account.address, sizeof(account.address), "taro@example.jp");
	(void)snprintf(account.user, sizeof(account.user), "taro@example.jp");
	(void)snprintf(account.imap.host, sizeof(account.imap.host), "imap.example.jp");
	account.imap.port = 993U;
	account.imap.secure = 1;
	(void)snprintf(account.smtp.host, sizeof(account.smtp.host), "smtp.example.jp");
	account.smtp.port = 465U;
	account.smtp.secure = 1;
	(void)ml_store_add_account(&account);

	/* Its message, with a file and a code, from yesterday. */
	memset(&message, 0, sizeof(message));
	message.account = 0;
	message.folder = ML_INBOX;
	message.flags = ML_UNREAD | ML_ATTACHMENT;
	message.uid = 100U;
	message.date = WORDS_NOW - 86400;
	message.from_name = "田中";
	message.from_address = "tanaka@example.jp";
	message.color = KL_RGB(0x2d9cdb);
	message.to = "taro@example.jp";
	message.cc = "";
	message.subject = "予定の件";
	message.date_short = "";
	message.date_long = "";
	message.body = "こんにちは。\n";
	message.file_name = "資料.pdf";
	message.file_detail = "File, 128 KB";
	message.file_size = 128U * 1024U;
	message.code = "482913";
	message.message_id = "<words-1@example.jp>";
	(void)ml_store_insert(&message);
}

/* Starts an account of the resident with its folders. */
static void
words_sample_start(
	struct words_sample *s,
	const char *stream)
{
	/* The card, and the folders with their parts; the user's own has a Japanese name. */
	memset(s, 0, sizeof(*s));
	(void)snprintf(s->view.card.id, sizeof(s->view.card.id), "%s", WORDS_ACCOUNT);
	(void)snprintf(s->view.card.address, sizeof(s->view.card.address), "taro@example.jp");
	s->view.card.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	s->view.folders = s->folders;
	s->view.lines = s->lines;
	(void)snprintf(s->view.stream, sizeof(s->view.stream), "%s", stream);
	words_sample_folder(s, "inbox", "Inbox", MB_ROLE_INBOX, 1);
	words_sample_folder(s, "sent", "Sent Items", MB_ROLE_SENT, 0);
	words_sample_folder(s, "drafts", "Drafts", MB_ROLE_DRAFTS, 0);
	words_sample_folder(s, "archive", "Archive", MB_ROLE_ARCHIVE, 0);
	words_sample_folder(s, "junk", "Junk Email", MB_ROLE_JUNK, 0);
	words_sample_folder(s, "trash", "Deleted Items", MB_ROLE_TRASH, 0);
}

/* Adds a folder to a sample. */
static void
words_sample_folder(
	struct words_sample *s,
	const char *stream,
	const char *name,
	enum mb_role role,
	long unread)
{
	struct mb_folder *folder;

	/* The next folder. */
	folder = &s->folders[s->view.folder_count];
	(void)snprintf(folder->stream, sizeof(folder->stream), "%s", stream);
	folder->id = (char *)name;
	folder->name = (char *)name;
	folder->role = role;
	folder->unread = unread;
	s->view.folder_count++;
}

/* Adds a message to the list of a sample. */
static void
words_sample_message(
	struct words_sample *s,
	const char *key,
	const char *subject,
	long long date,
	unsigned marks)
{
	struct mr_line *line;

	/* The next line. */
	line = &s->lines[s->view.count];
	line->key = (char *)key;
	line->item.from.name = "佐藤";
	line->item.from.address = "sato@example.jp";
	line->item.subject = (char *)subject;
	line->item.preview = "明日の会議です。";
	line->item.date = date;
	line->marks = marks;
	s->view.count++;
}

/* Adds a message to be sent to a sample. */
static void
words_sample_send(
	struct words_sample *s,
	const char *uuid,
	unsigned state,
	int unsure,
	const char *word)
{
	struct mr_send *send;

	/* The next one. */
	send = &s->sends[s->view.send_count];
	send->seq = s->view.send_count + 1U;
	(void)snprintf(send->uuid, sizeof(send->uuid), "%s", uuid);
	send->state = state;
	send->unsure = unsure;
	(void)snprintf(send->word, sizeof(send->word), "%s", word);
	send->detail = "詳細";
	send->to = "sato@example.jp";
	send->subject = "送る件";
	send->added = WORDS_NOW - 60;
	s->view.sends = s->sends;
	s->view.send_count++;
}

/* Gives the store a sample. */
static void
words_sample_put(
	struct words_sample *s)
{
	struct ml_shown *shown;
	int error;

	/* Made as the reader's thread makes it, then taken by the store. */
	shown = NULL;
	error = ml_shown_make(&s->view, WORDS_NOW, &shown);
	check("shown made", error == 0);
	if (error != 0)
		return;
	shown->allowed = ML_ALLOW_CHANGE | ML_ALLOW_SEND;
	error = ml_online_put(shown);
	check("shown taken", error == 0);
}

/* Shows a folder of the resident's account, with a message of it open. */
static void
words_show(
	struct ml_window *mailer,
	const char *stream,
	long selected)
{
	struct ml_request request;
	int taken;

	/* The folder, and the requests of the change taken. */
	ml_view_place(&mailer->view, WORDS_ACCOUNT, stream);
	ml_online_choose(WORDS_ACCOUNT, stream);
	do {
		taken = ml_view_take_request(&mailer->view, &request);
	} while (taken);
	mailer->view.selected = selected;
	mailer->view.opened = selected >= 0L;
	ml_status_show(mailer);
}

/* Draws the screens of an account by hand: the columns, a new message, the account pages. */
static void
words_screens(
	struct ml_window *mailer)
{
	static const unsigned char bytes[64];
	int error;

	/* The left column, the list and the reading page. */
	mailer->view.selected = 0;
	mailer->view.opened = 1;
	words_scene(mailer, "hand");

	/* A new message, with a file. */
	ml_view_action(&mailer->view, ML_ACTION_NEW, test_now_us);
	error = ml_view_attach(&mailer->view, "資料.pdf", "application/pdf", bytes, sizeof(bytes));
	check("attached", error == 0);
	words_scene(mailer, "compose");
	ml_view_action(&mailer->view, ML_ACTION_CANCEL, test_now_us);
	mailer->view.notice[0] = '\0';

	/* The page of a new account, then the form. */
	ml_view_action(&mailer->view, ML_ACTION_ADD_ACCOUNT, test_now_us);
	words_scene(mailer, "services");
	mailer->view.choosing = 0;
	words_scene(mailer, "form");
	kl_field_set(&mailer->view.setup_address, "taro@icloud.com");
	words_scene(mailer, "form-icloud");
	kl_field_set(&mailer->view.setup_address, "");
	ml_view_action(&mailer->view, ML_ACTION_CANCEL, test_now_us);

	/* The form of an account there is, with Remove Account. */
	ml_view_action(&mailer->view, ML_ACTION_EDIT_ACCOUNT, test_now_us);
	words_scene(mailer, "edit");
	ml_view_action(&mailer->view, ML_ACTION_CANCEL, test_now_us);
}

/* Draws the screens of the resident's account: waiting, empty, drafts and messages. */
static void
words_online(
	struct ml_window *mailer)
{
	static struct words_sample sample;

	/* A folder not read yet. */
	words_sample_start(&sample, "inbox");
	words_sample_put(&sample);
	words_show(mailer, "trash", -1L);
	words_scene(mailer, "waiting");

	/* An empty folder. */
	words_show(mailer, "inbox", -1L);
	words_scene(mailer, "empty");

	/* Messages: a plain one, a draft, one on its way, one moving to Drafts. */
	words_sample_message(&sample, "i/inbox/1", "会議", WORDS_NOW - 3600, 0U);
	words_sample_message(&sample, "d/2", "下書き", WORDS_NOW - 7200, MR_DRAFT);
	words_sample_message(&sample, "s/3", "送信中", WORDS_NOW - 9000, MR_SENDING);
	words_sample_message(&sample, "d/4", "移動中", WORDS_NOW - 9500, MR_DRAFT | MR_MOVING);
	words_sample_put(&sample);
	words_show(mailer, "inbox", 0L);
	words_scene(mailer, "message");
}

/* Draws each message of the Outbox. */
static void
words_outbox(
	struct ml_window *mailer)
{
	static struct words_sample sample;
	char scene[16];
	long at;

	/* One in each state, and one refused that may have arrived. */
	words_sample_start(&sample, MR_OUTBOX);
	words_sample_send(&sample, "00000000-0000-0000-0000-000000000001", MR_SEND_WAITS, 0, "");
	words_sample_send(&sample, "00000000-0000-0000-0000-000000000002", MR_SEND_AT_WORK, 0, "");
	words_sample_send(&sample, "00000000-0000-0000-0000-000000000003", MR_SEND_CHECKS, 0, "");
	words_sample_send(&sample, "00000000-0000-0000-0000-000000000004", MR_SEND_BLOCKED, 1, "send-refused");
	words_sample_put(&sample);
	for (at = 0L; at < 4L; at++) {
		(void)snprintf(scene, sizeof(scene), "outbox%ld", at);
		words_show(mailer, MR_OUTBOX, at);
		words_scene(mailer, scene);
	}
}

/* Draws the questions asked over the window. */
static void
words_questions(
	struct ml_window *mailer)
{
	struct ml_result result;
	const struct ml_shown *shown;

	/* The certificate of a server. */
	memset(&result, 0, sizeof(result));
	result.error = ML_ERROR_UNTRUSTED;
	(void)snprintf(result.host, sizeof(result.host), "imap.example.jp");
	(void)snprintf(result.text, sizeof(result.text), "Cannot sign in to imap.example.jp: its certificate is not trusted (x).");
	result.what = ML_FAILED_SIGN_IN;
	(void)snprintf(result.said, sizeof(result.said), "x");
	(void)snprintf(result.fingerprint, sizeof(result.fingerprint), "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
	ml_ask_trust(mailer, &result);
	words_scene(mailer, "trust");
	mailer->view.question = ML_QUESTION_NONE;

	/* Changes the service refused. */
	shown = ml_online_of(mailer->view.online);
	check("account shown", shown != NULL);
	if (shown != NULL) {
		((struct ml_shown *)shown)->refused = 3U;
		ml_ask_refused(mailer);
		words_scene(mailer, "refused");
		mailer->view.question = ML_QUESTION_NONE;
		((struct ml_shown *)shown)->refused = 0U;
	}

	/* The others, with the words the view gives them. */
	ml_view_ask(&mailer->view, ML_QUESTION_REMOVE, "Remove this account?",
	    "Mail forgets the account and its password on this computer. Its messages stay on the server.");
	words_scene(mailer, "remove");
	ml_view_ask(&mailer->view, ML_QUESTION_REMOVE_MESSAGE, "Delete this message for good?", "It cannot be brought back.");
	words_scene(mailer, "remove-message");
	ml_view_ask(&mailer->view, ML_QUESTION_DELETE_DRAFT, "Delete this draft?", "It cannot be brought back.");
	words_scene(mailer, "delete-draft");
	ml_view_ask(&mailer->view, ML_QUESTION_TWICE, "It may arrive twice.", "");
	words_scene(mailer, "twice");
	ml_view_ask(&mailer->view, ML_QUESTION_DISCARD, "Discard this message?", "It may have arrived already. It will not be sent, and it is not kept anywhere.");
	words_scene(mailer, "discard");
	(void)snprintf(mailer->view.details, sizeof(mailer->view.details), "詳細");
	ml_view_ask(&mailer->view, ML_QUESTION_DETAILS, "Details", "");
	words_scene(mailer, "details");
	mailer->view.question = ML_QUESTION_NONE;
}

/* In Japanese, every screen is drawn without an English word of Mail's. */
static void
words_test_japanese(void)
{
	static struct ml_window mailer;
	int error;

	/* A window at the default width, then in Japanese. */
	error = harness_init(&mailer, 1180U, WORDS_HEIGHT, 0);
	check("window made", error == 0);
	words_hand_store();
	words_language("ja");
	words_look_english = 1;
	words_screens(&mailer);
	words_online(&mailer);
	check("waiting said", words_part("\xe5\x8f\x97\xe4\xbf\xa1"));
	words_outbox(&mailer);
	words_questions(&mailer);
	words_look_english = 0;
	harness_release(&mailer);
	words_language("en");
}

/* A folder of the user's and a subject are drawn as they are. */
static void
words_test_names(void)
{
	static struct ml_window mailer;
	static struct words_sample sample;
	int error;

	/* A folder named Archive without the part, and a message about "Sent". */
	error = harness_init(&mailer, 1180U, WORDS_HEIGHT, 0);
	check("window made", error == 0);
	words_hand_store();
	words_language("ja");
	words_sample_start(&sample, "own");
	words_sample_folder(&sample, "own", "Archive", MB_ROLE_NONE, 0);
	words_sample_message(&sample, "i/own/1", "Sent", WORDS_NOW - 3600, 0U);
	words_sample_put(&sample);
	words_show(&mailer, "own", 0L);
	words_scene(&mailer, "own");
	check("folder name kept", words_drew("Archive"));
	check("subject kept", words_drew("Sent"));
	harness_release(&mailer);
	words_language("en");
}

/* The dates of a message, written again in each language. */
static void
words_test_dates(void)
{
	const struct ml_message *messages;
	struct ml_message message;
	size_t language;
	size_t count;
	size_t at;
	int differs;

	/* A message of each date. */
	words_hand_store();
	ml_store_release();
	for (at = 0; at < sizeof(words_dates) / sizeof(words_dates[0]); at++) {
		memset(&message, 0, sizeof(message));
		message.folder = ML_INBOX;
		message.uid = (uint32_t)at + 1U;
		message.date = words_dates[at];
		message.from_name = "田中";
		message.from_address = "tanaka@example.jp";
		message.to = "";
		message.cc = "";
		message.subject = "予定の件";
		message.date_short = "";
		message.date_long = "";
		message.body = "";
		(void)ml_store_insert(&message);
	}

	/* Each language writes them all. */
	for (language = 0; language < sizeof(words_written) / sizeof(words_written[0]); language++) {
		words_language(words_written[language].language);
		messages = ml_messages(&count);
		check("dates kept", count == sizeof(words_dates) / sizeof(words_dates[0]));
		for (at = 0; at < count; at++) {
			differs = strcmp(messages[at].date_short, words_written[language].short_text[at]);
			if (differs != 0)
				printf("  %s: short \"%s\", not \"%s\"\n", words_written[language].language, messages[at].date_short, words_written[language].short_text[at]);
			check("short date", differs == 0);
			differs = strcmp(messages[at].date_long, words_written[language].long_text[at]);
			if (differs != 0)
				printf("  %s: long \"%s\", not \"%s\"\n", words_written[language].language, messages[at].date_long, words_written[language].long_text[at]);
			check("long date", differs == 0);
		}
	}
	words_language("en");
}

/* Keeps one message of a date, the only one. */
static void
words_one_message(
	time_t date)
{
	struct ml_message message;

	/* No other message. */
	ml_store_release();

	/* The one. */
	memset(&message, 0, sizeof(message));
	message.folder = ML_INBOX;
	message.uid = 1U;
	message.date = date;
	message.from_name = "Ann";
	message.from_address = "ann@example.com";
	message.to = "";
	message.cc = "";
	message.subject = "Hello";
	message.date_short = "";
	message.date_long = "";
	message.body = "";
	(void)ml_store_insert(&message);
}

/* The short dates over the end of a year, in a leap year and over days of 23 and 25 hours, as the thread writes them and as the store does. */
static void
words_test_days(void)
{
	const struct ml_message *messages;
	char short_text[64];
	char long_text[192];
	size_t count;
	size_t at;
	int differs;

	/* Each case in its zone. */
	words_language("en");
	for (at = 0; at < sizeof(words_days) / sizeof(words_days[0]); at++) {
		(void)setenv("TZ", words_days[at].zone, 1);
		tzset();

		/* As the thread writes it. */
		ml_message_dates(words_days[at].when, words_days[at].now, short_text, sizeof(short_text), long_text, sizeof(long_text));
		differs = strcmp(short_text, words_days[at].words);
		if (differs != 0)
			printf("  %s: \"%s\", not \"%s\"\n", words_days[at].what, short_text, words_days[at].words);
		check("a day in English", differs == 0);

		/* As the store writes it again. */
		words_one_message(words_days[at].when);
		(void)ml_store_redate(words_days[at].now);
		messages = ml_messages(&count);
		differs = strcmp(messages[0].date_short, words_days[at].words);
		if (differs != 0)
			printf("  %s, again: \"%s\", not \"%s\"\n", words_days[at].what, messages[0].date_short, words_days[at].words);
		check("a day written again", differs == 0);
	}

	/* The zone of the other tests. */
	ml_store_release();
	(void)setenv("TZ", "UTC", 1);
	tzset();
}

/* The dates follow the day and the time zone while the window stays open. */
static void
words_test_moved(void)
{
	const struct ml_message *messages;
	time_t now;
	size_t count;
	int moved;

	/* A message of 31 December 2026 at 23:30, seen five minutes before the year ends. */
	words_language("en");
	now = (time_t)1798761300;
	words_one_message(now - 1500);
	moved = ml_store_redate(now);
	messages = ml_messages(&count);
	check("moved first", moved == 1 && strcmp(messages[0].date_short, "23:30") == 0);

	/* The same day, its last second and the next year's first. */
	moved = ml_store_redate(now + 299);
	check("moved same day", moved == 0);
	moved = ml_store_redate(now + 300);
	messages = ml_messages(&count);
	check("moved new year", moved == 1 && strcmp(messages[0].date_short, "Yesterday") == 0);

	/* Another zone, where it is the same day and the message is of today. */
	(void)setenv("TZ", "JST-9", 1);
	tzset();
	moved = ml_store_redate(now + 300);
	messages = ml_messages(&count);
	check("moved zone", moved == 1 && strcmp(messages[0].date_short, "08:30") == 0);
	check("moved zone long", strcmp(messages[0].date_long, "Friday, 1 January 2027 at 08:30") == 0);
	moved = ml_store_redate(now + 360);
	check("moved zone once", moved == 0);

	/* The zone of the other tests. */
	ml_store_release();
	(void)setenv("TZ", "UTC", 1);
	tzset();
}

/* What failed with a server, in English as the thread says it and in Japanese. */
static void
words_test_failed(void)
{
	struct ml_result result;
	char words[512];
	size_t at;
	int differs;

	/* In English, the sentence the thread would write. */
	words_language("en");
	memset(&result, 0, sizeof(result));
	(void)snprintf(result.host, sizeof(result.host), "mail.example.jp");
	result.what = ML_FAILED_SIGN_IN;
	result.error = ECONNREFUSED;
	ml_failed_words(&result, words, sizeof(words));
	differs = strcmp(words, "Cannot sign in to mail.example.jp: the server refused the connection.");
	check("failed in English", differs == 0);

	/* A server's own words stand in brackets after ours. */
	result.what = ML_FAILED_LOST;
	result.error = EPIPE;
	(void)snprintf(result.said, sizeof(result.said), "the server ended the session:  Autologout");
	ml_failed_words(&result, words, sizeof(words));
	differs = strcmp(words, "Lost the connection to mail.example.jp: the server ended the session (Autologout).");
	check("a goodbye in English", differs == 0);

	/* In Japanese, each thing that fails and each reason. */
	words_language("ja");
	for (at = 0; at < sizeof(words_failures) / sizeof(words_failures[0]); at++) {
		result.what = words_failures[at].what;
		result.error = words_failures[at].error;
		(void)snprintf(result.said, sizeof(result.said), "%s", words_failures[at].said);
		(void)snprintf(result.text, sizeof(result.text), "The words of the thread.");
		ml_failed_words(&result, words, sizeof(words));
		differs = strcmp(words, words_failures[at].words);
		if (differs != 0)
			printf("  failure %zu: \"%s\"\n", at, words);
		check("failed in Japanese", differs == 0);
	}
	words_language("en");
}

/* Back in English, every word is the word it was. */
static void
words_test_back(void)
{
	static struct ml_window mailer;
	static char first[sizeof(words_record)];
	int error;
	int differs;

	/* The screens in English. */
	error = harness_init(&mailer, 1180U, WORDS_HEIGHT, 0);
	check("window made", error == 0);
	words_hand_store();
	words_language("en");
	words_record_length = 0U;
	words_screens(&mailer);
	words_online(&mailer);
	words_outbox(&mailer);
	harness_release(&mailer);
	(void)snprintf(first, sizeof(first), "%s", words_record);

	/* Japanese, then English again. */
	error = harness_init(&mailer, 1180U, WORDS_HEIGHT, 0);
	check("window made", error == 0);
	words_hand_store();
	words_language("ja");
	words_screens(&mailer);
	words_language("en");
	harness_release(&mailer);
	error = harness_init(&mailer, 1180U, WORDS_HEIGHT, 0);
	check("window made", error == 0);
	words_hand_store();
	words_language("ja");
	words_language("en");
	words_record_length = 0U;
	words_screens(&mailer);
	words_online(&mailer);
	words_outbox(&mailer);
	harness_release(&mailer);
	differs = strcmp(first, words_record);
	check("English as before", differs == 0);
}

/* In German, every button holds its words and no two overlap, wide and narrow. */
static void
words_test_german(void)
{
	static const uint32_t widths[] = { 640U, 1024U };
	static struct ml_window mailer;
	size_t at;
	int error;

	/* Each width. */
	for (at = 0; at < sizeof(widths) / sizeof(widths[0]); at++) {
		error = harness_init(&mailer, widths[at], WORDS_HEIGHT, 0);
		check("window made", error == 0);
		words_hand_store();
		words_language("de");
		words_look_buttons = 1;
		words_screens(&mailer);
		words_online(&mailer);
		words_outbox(&mailer);
		words_look_buttons = 0;
		harness_release(&mailer);
		words_language("en");
	}
}

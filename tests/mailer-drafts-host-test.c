/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the drafts of Mail's window for an account the resident keeps
 * (mailer/writing.c, feed.c, main.c, view.c, account-read.c, shown.c): what
 * is written is kept 2 seconds after it changed and before anything takes its
 * place, a draft comes back as it was, and nothing is lost when a file cannot
 * be written, the process stops or the account goes.
 *
 * The harness is that of the feed's test (mailer-feed-host-test.c), taken in
 * whole.  The window has no right to send yet; the test adds it to the forms
 * the feed makes, so that the writing shows.  What was kept is read back with
 * the drafts' own reading, and every expected value is worked out from what
 * the user did.
 */

#define main feed_test_main
#include "tests/mailer-feed-host-test.c"
#undef main

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailer/mailer.h"

#include <dirent.h>

/* The drafts read back at most. */
#define DRAFT_SEEN_MAX		32U

/* How the drafts' steps are made to fail, and counted. */
static int hook_enospc;			/* ENOSPC at every write */
static int hook_kill_at;		/* the process ends at this step; 0: none */
static int hook_steps;
static unsigned store_count;
static char forget_after[PATH_MAX + 16];	/* forget.json made after the next store */

int __real_mb_draft_store(const char *directory, struct mb_draft *draft);
int __wrap_mb_draft_store(const char *directory, struct mb_draft *draft);
int __real_ml_shown_make(const struct mr_view *view, time_t now, struct ml_shown **shown);
int __wrap_ml_shown_make(const struct mr_view *view, time_t now, struct ml_shown **shown);
int mb_draft_test_point(const char *point);

static void drafts_account(struct test_account *account, const char *mail, const char *id, int drafts);
static size_t drafts_of(const struct test_account *account, struct mb_draft **list);
static int draft_has_subject(const struct test_account *account, const char *subject);
static void draft_make(const struct test_account *account, const char *to, const char *subject, const char *body, int unsure, char uuid[37]);
static size_t local_drafts(const char *part);
static void touch_file(const char *path);
static void window_type(const char *text);
static void window_field(const char *label, const char *text);
static void window_erase(void);
static void window_click_last(const char *text);
static void window_new(void);
static void window_action(unsigned action);
static void window_click_word(const char *text);
static void view_prepare(struct ml_view *view, const char *id);
static int view_keep(struct ml_view *view, struct ml_feed *feed, uint64_t now_us, struct ml_feed_news *news);
static int feed_draft_news(struct ml_feed *feed, struct ml_feed_news *news, long milliseconds);
static void news_drop(struct ml_feed_news *news);
static void test_files(void);
static void test_stops(void);
static void test_full(void);
static void test_gone(void);
static void window_save(void);
static void window_leave(void);
static void window_quit(void);
static void window_failing(void);
static void window_account_gone(void);
static void window_list(void);
static void window_delete(void);

/* Runs every part and tells how many checks failed. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 4) {
		printf("mailer-drafts: FAIL (usage)\n");
		return 2;
	}
	test_font_path = argv[1];
	test_fallback_path = argv[2];
	test_picture_path = argv[3];

	test_window(window_save);
	test_files();
	test_window(window_leave);
	test_window(window_quit);
	test_stops();
	test_full();
	test_window(window_failing);
	test_gone();
	test_window(window_account_gone);
	test_window(window_list);
	test_window(window_delete);

	/* Reports the failures. */
	if (failures != 0) {
		printf("mailer-drafts: FAIL (%d)\n", failures);
		return 1;
	}

	printf("mailer-drafts: PASS\n");
	return 0;
}

/* Counts the steps of the drafts' writes, and fails or stops at the one chosen. */
int
mb_draft_test_point(
	const char *point)
{
	int same;

	hook_steps++;
	if (hook_kill_at != 0 && hook_steps == hook_kill_at)
		_exit(7);

	same = strcmp(point, "write");
	if (hook_enospc && same == 0)
		return ENOSPC;

	return 0;
}

/* Counts the stores, and marks the account for removal just after one when asked. */
int
__wrap_mb_draft_store(
	const char *directory,
	struct mb_draft *draft)
{
	int error;

	error = __real_mb_draft_store(directory, draft);
	store_count++;
	if (forget_after[0] != '\0') {
		touch_file(forget_after);
		forget_after[0] = '\0';
	}

	return error;
}

/* Gives the account the right to send, which the window does not have yet. */
int
__wrap_ml_shown_make(
	const struct mr_view *view,
	time_t now,
	struct ml_shown **shown)
{
	int error;

	error = __real_ml_shown_make(view, now, shown);
	if (error == 0)
		(*shown)->allowed |= ML_ALLOW_SEND;

	return error;
}

/* An account with a table: Inbox, Trash and, when asked, a folder of drafts. */
static void
drafts_account(
	struct test_account *account,
	const char *mail,
	const char *id,
	int drafts)
{
	struct ol_queue_ops operations;
	struct mb_folder folders[3];
	struct ol_batch *batch;
	char table[PATH_MAX + 16];
	size_t count;
	int error;

	test_account_make(account, mail, id, 0);
	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	error = ol_db_open(table, OL_DB_WRITE, &account->db, NULL);
	CHECK(error == 0);
	memset(&operations, 0, sizeof(operations));
	error = ol_queue_open(account->db, account->path, 0U, &operations, NULL, &account->queue);
	CHECK(error == 0);

	test_folder_fill(&folders[0], TEST_INBOX_ID, "Inbox", MB_ROLE_INBOX, account->inbox);
	test_folder_fill(&folders[1], "id-trash", "Trash", MB_ROLE_TRASH, account->other);
	count = 2U;
	if (drafts) {
		test_folder_fill(&folders[2], "id-drafts", "Drafts", MB_ROLE_DRAFTS, account->sent);
		count = 3U;
	}
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_folders_put(account->db, batch, folders, count);
	CHECK(error == 0);
	error = mb_can_put(batch, MB_CAN_MOVE);
	CHECK(error == 0);
	error = ol_db_commit(account->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Reads the drafts of an account; the caller frees them with mb_drafts_free. */
static size_t
drafts_of(
	const struct test_account *account,
	struct mb_draft **list)
{
	size_t count;
	size_t damaged;
	int error;

	*list = NULL;
	count = 0U;
	damaged = 0U;
	error = mb_drafts_read(account->path, list, &count, &damaged);
	CHECK(error == 0 && damaged == 0U);
	return count;
}

/* Whether a draft of the account has this subject. */
static int
draft_has_subject(
	const struct test_account *account,
	const char *subject)
{
	struct mb_draft *list;
	size_t count;
	size_t index;
	int found;

	found = 0;
	count = drafts_of(account, &list);
	for (index = 0; index < count; index++) {
		if (list[index].subject != NULL && strcmp(list[index].subject, subject) == 0)
			found = 1;
	}
	mb_drafts_free(list, count);
	return found;
}

/* Stores a draft, as an earlier run left it. */
static void
draft_make(
	const struct test_account *account,
	const char *to,
	const char *subject,
	const char *body,
	int unsure,
	char uuid[37])
{
	struct mb_draft draft;
	int error;

	mb_draft_init(&draft);
	if (to != NULL)
		draft.to = strdup(to);
	if (subject != NULL)
		draft.subject = strdup(subject);
	if (body != NULL)
		draft.body = strdup(body);
	draft.unsure = unsure;
	error = mb_draft_store(account->path, &draft);
	CHECK(error == 0);
	if (uuid != NULL)
		(void)snprintf(uuid, 37U, "%s", draft.uuid);
	mb_draft_clear(&draft);
}

/* Counts the messages of the local folder Drafts that hold a text. */
static size_t
local_drafts(
	const char *part)
{
	char path[PATH_MAX];
	char file[PATH_MAX + 512];
	char bytes[16384];
	const struct dirent *entry;
	DIR *folder;
	FILE *stream;
	size_t got;
	size_t count;

	(void)snprintf(path, sizeof(path), "%s/Documents/Mail/Drafts", getenv("HOME"));
	folder = opendir(path);
	if (folder == NULL)
		return 0;

	count = 0;
	for (;;) {
		entry = readdir(folder);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		(void)snprintf(file, sizeof(file), "%s/%s", path, entry->d_name);
		stream = fopen(file, "r");
		if (stream == NULL)
			continue;
		got = fread(bytes, 1U, sizeof(bytes) - 1U, stream);
		bytes[got] = '\0';
		(void)fclose(stream);
		if (strstr(bytes, part) != NULL)
			count++;
	}
	(void)closedir(folder);
	return count;
}

/* Makes an empty file. */
static void
touch_file(
	const char *path)
{
	FILE *stream;

	stream = fopen(path, "w");
	CHECK(stream != NULL);
	if (stream != NULL)
		(void)fclose(stream);
}

/* Types text into the field with the keyboard, as an input method commits it. */
static void
window_type(
	const char *text)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_TEXT_COMMIT;
	(void)snprintf(input.text, sizeof(input.text), "%s", text);
	window_input(&input);
	window_for(100);
}

/* Clicks into the field after a label of the writing, and types. */
static void
window_field(
	const char *label,
	const char *text)
{
	window_look();
	window_click(label, 150);
	window_for(100);
	window_type(text);
}

/* Takes the character before the caret off. */
static void
window_erase(
	void)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_TEXT_DELETE;
	input.before = 1U;
	window_input(&input);
	window_for(100);
}

/* Clicks the last drawing of a text (the button of a question over the window). */
static void
window_click_last(
	const char *text)
{
	struct kl_window_event input;
	const struct test_word *word;
	size_t index;

	word = NULL;
	for (index = 0; index < word_count; index++) {
		if (strcmp(words[index].text, text) == 0)
			word = &words[index];
	}
	CHECK(word != NULL);
	if (word == NULL)
		return;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_MOTION;
	input.x = word->x + 5;
	input.y = word->baseline - 5;
	window_input(&input);
	input.kind = KL_WINDOW_BUTTON;
	input.code = KL_BUTTON_LEFT;
	input.pressed = 1;
	input.arrival_us = (uint64_t)test_now() * 1000U;
	window_input(&input);
	input.pressed = 0;
	input.arrival_us += 1000U;
	window_input(&input);
	window_for(400);
	window_look();
}

/* Opens a new message. */
static void
window_new(
	void)
{
	window_action(ML_ACTION_NEW);
	CHECK(window_has("Attach..."));
}

/* Carries out an action of the menu. */
static void
window_action(
	unsigned action)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_ACTION;
	input.code = action;
	window_input(&input);
	window_for(400);
	window_look();
}

/* Clicks a text and waits for what comes of it. */
static void
window_click_word(
	const char *text)
{
	window_look();
	window_click(text, 5);
	window_for(600);
	window_look();
}

/* A writing of an account, without a window. */
static void
view_prepare(
	struct ml_view *view,
	const char *id)
{
	int error;

	error = ml_view_init(view);
	CHECK(error == 0);
	(void)snprintf(view->online, sizeof(view->online), "%s", id);
	view->composing = 1;
	ml_view_writing_start(view, NULL);
}

/* Keeps the writing 3 s after it changed, and waits for how it went; 1 when news came. */
static int
view_keep(
	struct ml_view *view,
	struct ml_feed *feed,
	uint64_t now_us,
	struct ml_feed_news *news)
{
	struct ml_kept *kept;
	int made;
	int error;
	int got;

	made = ml_view_writing_due(view, now_us, 0);
	CHECK(made == 0);
	made = ml_view_writing_due(view, now_us + 3000000U, 0);
	CHECK(made == 1);
	kept = ml_view_take_kept(view);
	CHECK(kept != NULL);
	error = ml_feed_keep(feed, kept);
	CHECK(error == 0);
	got = feed_draft_news(feed, news, 3000);
	CHECK(got);
	return got;
}

/* Takes news until that of a draft comes. */
static int
feed_draft_news(
	struct ml_feed *feed,
	struct ml_feed_news *news,
	long milliseconds)
{
	long long deadline;
	int taken;

	deadline = test_now() + milliseconds;
	for (;;) {
		taken = ml_feed_take(feed, news);
		if (taken && (news->kind == ML_FEED_DRAFT || news->kind == ML_FEED_DRAFT_OPENED))
			return 1;
		if (taken) {
			news_drop(news);
			continue;
		}
		if (test_now() >= deadline)
			return 0;
		test_sleep(10);
	}
}

/* Frees what a piece of news carries. */
static void
news_drop(
	struct ml_feed_news *news)
{
	size_t index;

	ml_shown_free(news->shown);
	free(news->ids);
	mr_body_clear(&news->body);
	ml_kept_free(news->kept);
	if (news->files != NULL && news->draft != NULL) {
		for (index = 0; index < news->draft->file_count; index++)
			free(news->files[index].data);
	}
	free(news->files);
	if (news->draft != NULL)
		mb_draft_clear(news->draft);
	free(news->draft);
}

/*
 * Attached files are written once, keep their numbers, and the draft names
 * what is left after one is taken off.
 */
static void
test_files(
	void)
{
	static unsigned char big[12U * 1024U * 1024U];
	static unsigned char small[1024];
	struct test_account a;
	struct ml_view view;
	struct ml_feed *feed;
	struct ml_feed_news news;
	struct mb_draft *list;
	struct stat first;
	struct stat again;
	unsigned char *bytes;
	char mail[PATH_MAX];
	char path[PATH_MAX + 64];
	size_t length;
	size_t count;
	uint64_t now;
	int error;
	int failed;

	test_home("e2", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	receiver_start(mail);
	receiver_status_account("acct-a");
	feed = open_feed(mail);
	view_prepare(&view, "acct-a");
	now = 10000000U;

	memset(big, 'b', sizeof(big));
	memset(small, 's', sizeof(small));
	kl_field_set(&view.to, "files@example.net");
	error = ml_view_attach(&view, "big.bin", "application/octet-stream", big, sizeof(big));
	CHECK(error == 0);
	error = ml_view_attach(&view, "small.txt", "text/plain", small, sizeof(small));
	CHECK(error == 0);
	(void)view_keep(&view, feed, now, &news);
	CHECK(news.error == 0 && news.local == 0);
	news_drop(&news);

	count = drafts_of(&a, &list);
	CHECK(count == 1U && list[0].file_count == 2U);
	CHECK(count == 1U && list[0].files[0].number == 1U && list[0].files[1].number == 2U);
	(void)snprintf(path, sizeof(path), "%s/drafts/%s.1", a.path, count == 1U ? list[0].uuid : "");
	mb_drafts_free(list, count);
	failed = stat(path, &first);
	CHECK(failed == 0 && first.st_size == (off_t)sizeof(big));

	/* The words alone changed: the files are not written again. */
	test_sleep(1100);
	kl_text_area_set(&view.body, "more words");
	(void)view_keep(&view, feed, now + 10000000U, &news);
	CHECK(news.error == 0);
	news_drop(&news);
	failed = stat(path, &again);
	CHECK(failed == 0 && again.st_mtim.tv_sec == first.st_mtim.tv_sec && again.st_mtim.tv_nsec == first.st_mtim.tv_nsec);

	/* The first taken off: what stays is the second, with its own bytes. */
	ml_view_attach_remove(&view, 0U);
	(void)view_keep(&view, feed, now + 20000000U, &news);
	CHECK(news.error == 0);
	news_drop(&news);
	count = drafts_of(&a, &list);
	CHECK(count == 1U && list[0].file_count == 1U && list[0].files[0].number == 2U);
	if (count == 1U && list[0].file_count == 1U) {
		error = mb_draft_file_bytes(a.path, &list[0], 0U, &bytes, &length);
		CHECK(error == 0 && length == sizeof(small) && bytes[0] == 's');
		free(bytes);
	}
	mb_drafts_free(list, count);
	failed = stat(path, &again);
	CHECK(failed != 0);

	/* One more takes the next number, not the freed one. */
	error = ml_view_attach(&view, "third.txt", "text/plain", small, 4U);
	CHECK(error == 0);
	(void)view_keep(&view, feed, now + 30000000U, &news);
	CHECK(news.error == 0);
	news_drop(&news);
	count = drafts_of(&a, &list);
	CHECK(count == 1U && list[0].file_count == 2U && list[0].files[1].number == 3U);
	mb_drafts_free(list, count);

	ml_view_release(&view);
	ml_feed_close(feed);
	receiver_stop();
	test_account_close(&a);
}

/*
 * A process stopped at any step of keeping leaves the draft as it was, or as
 * it is to be, whole.
 */
static void
test_stops(
	void)
{
	struct test_account a;
	struct ml_view view;
	struct ml_feed *feed;
	struct ml_feed_news news;
	struct mb_draft draft;
	struct mb_draft read;
	struct ml_attachment files[ML_ATTACH_MAX];
	unsigned char *bytes;
	char mail[PATH_MAX];
	char uuid[37];
	char before[64];
	char after[64];
	size_t length;
	size_t index;
	size_t had;
	pid_t child;
	pid_t waited;
	int status;
	int error;
	int old;
	int new;
	int point;

	test_home("e4", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	draft_make(&a, "stop@example.net", "stop", "v0", 0, uuid);
	receiver_start(mail);
	receiver_status_account("acct-a");

	for (point = 1; point <= 20; point++) {
		/* What is on the disk before. */
		mb_draft_init(&read);
		error = mb_draft_read(a.path, uuid, &read);
		CHECK(error == 0);
		(void)snprintf(before, sizeof(before), "%s", read.body != NULL ? read.body : "");
		had = read.file_count;
		mb_draft_clear(&read);
		(void)snprintf(after, sizeof(after), "v%d", point);

		(void)fflush(stdout);
		child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			/* The draft written again, with one more file, and new words. */
			feed = open_feed(mail);
			error = ml_view_init(&view);
			memset(files, 0, sizeof(files));
			mb_draft_init(&draft);
			error = mb_draft_read(a.path, uuid, &draft);
			for (index = 0; error == 0 && index < draft.file_count; index++) {
				(void)snprintf(files[index].name, sizeof(files[index].name), "%s", draft.files[index].name);
				error = mb_draft_file_bytes(a.path, &draft, index, &files[index].data, &files[index].length);
			}
			ml_view_write_draft(&view, "acct-a", &draft, files);
			if (view.attachment_count >= 3U)
				ml_view_attach_remove(&view, 0U);
			kl_text_area_set(&view.body, after);
			(void)ml_view_attach(&view, "more.txt", "text/plain", (const unsigned char *)after, strlen(after));
			hook_steps = 0;
			hook_kill_at = point;
			(void)view_keep(&view, feed, 1000000U, &news);
			_exit(0);
		}
		status = 0;
		waited = waitpid(child, &status, 0);
		CHECK(waited == child && WIFEXITED(status));

		/* The old draft or the new one, with every file it names. */
		mb_draft_init(&read);
		error = mb_draft_read(a.path, uuid, &read);
		CHECK(error == 0);
		old = read.body != NULL && strcmp(read.body, before) == 0;
		new = read.body != NULL && strcmp(read.body, after) == 0;
		CHECK(old || new);
		CHECK(!old || read.file_count == had);
		for (index = 0; index < read.file_count; index++) {
			error = mb_draft_file_bytes(a.path, &read, index, &bytes, &length);
			CHECK(error == 0);
			if (error == 0)
				free(bytes);
		}
		mb_draft_clear(&read);
	}

	receiver_stop();
	test_account_close(&a);
}

/* A full disk tells why, keeps the writing, and the next keeping writes it. */
static void
test_full(
	void)
{
	struct test_account a;
	struct ml_view view;
	struct ml_feed *feed;
	struct ml_feed_news news;
	struct mb_draft *list;
	struct ml_kept *kept;
	char mail[PATH_MAX];
	size_t count;
	int error;

	test_home("e5f", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	receiver_start(mail);
	receiver_status_account("acct-a");
	feed = open_feed(mail);
	view_prepare(&view, "acct-a");
	kl_field_set(&view.subject, "full");
	error = ml_view_attach(&view, "f.txt", "text/plain", (const unsigned char *)"abc", 3U);
	CHECK(error == 0);

	hook_enospc = 1;
	(void)view_keep(&view, feed, 1000000U, &news);
	CHECK(news.error == ENOSPC && news.kept == NULL);
	news_drop(&news);
	count = drafts_of(&a, &list);
	CHECK(count == 0U);
	mb_drafts_free(list, count);

	/* The window makes it again, with the bytes it had given. */
	ml_view_writing_failed(&view, 5000000U);
	hook_enospc = 0;
	(void)view_keep(&view, feed, 5000000U, &news);
	CHECK(news.error == 0);
	news_drop(&news);
	count = drafts_of(&a, &list);
	CHECK(count == 1U && list[0].file_count == 1U);
	mb_drafts_free(list, count);

	/* One the window let go of comes back whole. */
	hook_enospc = 1;
	kl_field_set(&view.subject, "full again");
	(void)ml_view_writing_leave(&view);
	CHECK(!view.composing);
	kept = ml_view_take_kept(&view);
	error = ml_feed_keep(feed, kept);
	CHECK(error == 0);
	(void)feed_draft_news(feed, &news, 3000);
	CHECK(news.error == ENOSPC && news.kept != NULL);
	error = ml_view_writing_restore(&view, news.kept, 9000000U);
	CHECK(error == 1);
	news.kept = NULL;
	CHECK(view.composing && view.attachment_count == 1U && view.attachments[0].length == 3U);
	CHECK(strcmp(view.subject.text, "full again") == 0);
	news_drop(&news);
	hook_enospc = 0;

	ml_view_release(&view);
	ml_feed_close(feed);
	receiver_stop();
	test_account_close(&a);
}

/*
 * An account that goes: the writing goes to the local folder Drafts, whether
 * the mark was there before the draft was stored or came after it.
 */
static void
test_gone(
	void)
{
	static const char *const names[] = { "before", "after", "none" };
	struct test_account a;
	struct ml_view view;
	struct ml_feed *feed;
	struct ml_feed_news news;
	char mail[PATH_MAX];
	char forget[PATH_MAX + 16];
	char home[16];
	size_t count;
	int round;
	int error;

	for (round = 0; round < 3; round++) {
		(void)snprintf(home, sizeof(home), "e6%s", names[round]);
		test_home(home, mail, sizeof(mail));
		drafts_account(&a, mail, "acct-a", 1);
		receiver_start(mail);
		receiver_status_account("acct-a");
		feed = open_feed(mail);
		view_prepare(&view, "acct-a");
		kl_field_set(&view.subject, "gone-subject");
		error = ml_view_attach(&view, "g.txt", "text/plain", (const unsigned char *)"abc", 3U);
		CHECK(error == 0);

		(void)snprintf(forget, sizeof(forget), "%s/forget.json", a.path);
		if (round == 0)
			touch_file(forget);
		if (round == 1)
			(void)snprintf(forget_after, sizeof(forget_after), "%s", forget);
		(void)view_keep(&view, feed, 1000000U, &news);
		CHECK(news.error == 0);
		CHECK(news.local == (round != 2));
		news_drop(&news);

		/* The local copy has the attachment; without a mark there is none. */
		count = local_drafts("Subject: gone-subject");
		CHECK(count == (size_t)(round != 2));
		count = local_drafts("g.txt");
		CHECK(count == (size_t)(round != 2));

		ml_view_release(&view);
		ml_feed_close(feed);
		receiver_stop();
		test_account_close(&a);
	}
}

/*
 * A new message is kept 2 s after it changed, again while the typing goes on,
 * and a reply opened and closed keeps nothing.
 */
static void
window_save(
	void)
{
	struct test_account a;
	struct mb_draft *list;
	char mail[PATH_MAX];
	char uuid[37];
	char expected[64];
	size_t count;
	unsigned stores;
	int index;

	test_home("w-e1", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	test_put(&a, a.inbox, "Hello", 1000);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);

	window_new();
	window_field("To", "bob@example.net");
	window_field("Subject", "Plan");
	window_for(2600);
	window_look();
	count = drafts_of(&a, &list);
	CHECK(count == 1U);
	CHECK(count == 1U && list[0].to != NULL && strcmp(list[0].to, "bob@example.net") == 0);
	CHECK(count == 1U && list[0].subject != NULL && strcmp(list[0].subject, "Plan") == 0);
	uuid[0] = '\0';
	if (count == 1U)
		(void)snprintf(uuid, sizeof(uuid), "%s", list[0].uuid);
	mb_drafts_free(list, count);
	CHECK(window_has("Delete Draft"));
	window_picture("compose");

	/* 10 s of typing: kept about every 2 s, one draft. */
	stores = store_count;
	(void)snprintf(expected, sizeof(expected), "Plan");
	for (index = 0; index < 20; index++) {
		window_type("x");
		window_for(400);
		(void)strcat(expected, "x");
	}
	CHECK(store_count - stores >= 4U && store_count - stores <= 6U);
	window_for(2600);
	count = drafts_of(&a, &list);
	CHECK(count == 1U && strcmp(list[0].uuid, uuid) == 0);
	CHECK(count == 1U && list[0].subject != NULL && strcmp(list[0].subject, expected) == 0);
	mb_drafts_free(list, count);

	/* Cancel: kept, and told. */
	window_action(ML_ACTION_CANCEL);
	CHECK(window_has("Saved in Drafts"));
	window_for(4000);

	/* A reply opened and closed keeps nothing. */
	window_click_word("Hello");
	window_action(ML_ACTION_REPLY);
	CHECK(window_has("Attach..."));
	window_action(ML_ACTION_CANCEL);
	CHECK(!window_has("Saved in Drafts"));
	window_for(2600);
	count = drafts_of(&a, &list);
	CHECK(count == 1U);
	mb_drafts_free(list, count);

	/* Everything emptied, then closed: the draft goes. */
	window_new();
	window_field("Subject", "q");
	window_for(2600);
	count = drafts_of(&a, &list);
	CHECK(count == 2U);
	mb_drafts_free(list, count);
	window_erase();
	window_for(2600);
	window_look();
	CHECK(window_has("Attach..."));
	CHECK(!window_has("Delete Draft"));
	count = drafts_of(&a, &list);
	CHECK(count == 1U);
	mb_drafts_free(list, count);
	window_action(ML_ACTION_CANCEL);
	window_for(600);
	count = drafts_of(&a, &list);
	CHECK(count == 1U);
	mb_drafts_free(list, count);

	window_close();
	receiver_stop();
	test_account_close(&a);
}

/* Each way out of the writing keeps what was typed just before it. */
static void
window_leave(
	void)
{
	struct test_account a;
	char mail[PATH_MAX];

	test_home("w-e3", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	test_put(&a, a.inbox, "Alpha", 1000);
	test_put(&a, a.inbox, "Bravo", 2000);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_click_word("Alpha");

	/* Another folder. */
	window_new();
	window_field("Subject", "s-folder");
	window_click_word("Trash");
	CHECK(draft_has_subject(&a, "s-folder"));
	window_click_word("Inbox");

	/* Another message. */
	window_new();
	window_field("Subject", "s-message");
	window_click_word("Bravo");
	CHECK(draft_has_subject(&a, "s-message"));

	/* New Message again. */
	window_new();
	window_field("Subject", "s-new");
	window_action(ML_ACTION_NEW);
	CHECK(draft_has_subject(&a, "s-new"));

	/* Reply. */
	window_field("Subject", "s-reply");
	window_action(ML_ACTION_REPLY);
	CHECK(draft_has_subject(&a, "s-reply"));
	window_action(ML_ACTION_CANCEL);

	/* The form of an account. */
	window_new();
	window_field("Subject", "s-form");
	window_action(ML_ACTION_ADD_ACCOUNT);
	CHECK(draft_has_subject(&a, "s-form"));
	window_click_word("Cancel");

	/* The window closed. */
	window_new();
	window_field("Subject", "s-close");
	window_close();
	CHECK(draft_has_subject(&a, "s-close"));

	receiver_stop();
	test_account_close(&a);
}

/* Quit keeps what was typed just before it. */
static void
window_quit(
	void)
{
	struct test_account a;
	struct kl_window_event input;
	char mail[PATH_MAX];

	test_home("w-e3q", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);

	window_new();
	window_field("Subject", "s-quit");
	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_ACTION;
	input.code = ML_ACTION_QUIT;
	window_input(&input);
	window_for(1500);
	CHECK(turn_done);
	if (turn_done)
		(void)pthread_join(window_thread, NULL);
	CHECK(draft_has_subject(&a, "s-quit"));

	receiver_stop();
	test_account_close(&a);
}

/*
 * A draft that cannot be written is told and stays; closing that fails brings
 * it back, and only the second Quit closes the window.
 */
static void
window_failing(
	void)
{
	struct test_account a;
	struct kl_window_event input;
	char mail[PATH_MAX];
	char drafts[PATH_MAX + 16];
	int changed;

	test_home("w-e5", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);

	window_new();
	window_field("Subject", "e5");
	window_for(2600);
	CHECK(draft_has_subject(&a, "e5"));

	/* The disk full. */
	hook_enospc = 1;
	window_type("x");
	window_for(2600);
	window_look();
	CHECK(window_has("The draft could not be saved: the disk is full."));
	CHECK(window_has("Attach..."));
	window_picture("full");
	hook_enospc = 0;
	window_for(2600);
	CHECK(draft_has_subject(&a, "e5x"));

	/* A directory that cannot be written; Cancel brings the writing back. */
	(void)snprintf(drafts, sizeof(drafts), "%s/drafts", a.path);
	changed = chmod(drafts, 0500);
	CHECK(changed == 0);
	window_type("y");
	window_action(ML_ACTION_CANCEL);
	window_for(600);
	window_look();
	CHECK(window_has("Attach..."));
	CHECK(window_has("e5xy"));
	CHECK(window_has("The draft could not be saved."));

	/* Quit is held once, then closes. */
	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_ACTION;
	input.code = ML_ACTION_QUIT;
	window_input(&input);
	window_for(1500);
	CHECK(!turn_done);
	window_look();
	CHECK(window_has("e5xy"));
	window_input(&input);
	window_for(1500);
	CHECK(turn_done);
	if (turn_done)
		(void)pthread_join(window_thread, NULL);
	changed = chmod(drafts, 0700);
	CHECK(changed == 0);

	receiver_stop();
	test_account_close(&a);
}

/* The account removed while writing: the draft is kept on this computer, and told. */
static void
window_account_gone(
	void)
{
	struct test_account a;
	struct test_account b;
	char mail[PATH_MAX];
	char moved[PATH_MAX + 16];
	int failed;

	test_home("w-e6", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	drafts_account(&b, mail, "acct-b", 1);
	test_put(&b, b.inbox, "Other", 1000);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);

	window_new();
	window_field("Subject", "w-gone");
	window_for(2600);
	CHECK(draft_has_subject(&a, "w-gone"));

	/* Its directory goes (moved away: nothing is removed). */
	(void)snprintf(moved, sizeof(moved), "%s-gone", a.path);
	failed = rename(a.path, moved);
	CHECK(failed == 0);
	window_for(2500);
	window_look();
	CHECK(window_has("The account was removed. The draft was saved on this computer."));
	CHECK(local_drafts("Subject: w-gone") == 1U);
	CHECK(window_has("Attach..."));
	CHECK(!window_has("Delete Draft"));

	window_close();
	receiver_stop();
	test_account_close(&a);
	test_account_close(&b);
}

/*
 * The folder of drafts: those on this computer above the service's, a draft
 * opened as it was, and the row "Drafts" of an account without that folder
 * only while there are drafts.
 */
static void
window_list(
	void)
{
	struct test_account a;
	struct mb_draft *list;
	const struct test_word *first;
	const struct test_word *second;
	const struct test_word *third;
	const struct test_word *service;
	char mail[PATH_MAX];
	char uuid[37];
	size_t count;

	test_home("w-e7", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 1);
	test_put(&a, a.sent, "Server-one", 1000);
	test_put(&a, a.sent, "Server-two", 2000);
	draft_make(&a, "old@example.net", "Oldest", "old body", 0, NULL);
	test_sleep(1100);
	draft_make(&a, NULL, "NoTo", "middle body", 0, NULL);
	test_sleep(1100);
	draft_make(&a, "new@example.net", NULL, "newest body", 0, uuid);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);

	window_click_word("Drafts");
	window_picture("list");
	CHECK(window_has("To: new@example.net"));
	CHECK(window_has("(No subject)"));
	CHECK(window_has("(No recipient)"));
	CHECK(window_has("newest body"));
	first = window_word("To: new@example.net");
	second = window_word("(No recipient)");
	third = window_word("To: old@example.net");
	service = window_word("Server-two");
	CHECK(first != NULL && second != NULL && third != NULL && service != NULL);
	if (first != NULL && second != NULL && third != NULL && service != NULL)
		CHECK(first->baseline < second->baseline && second->baseline < third->baseline && third->baseline < service->baseline);

	/* Opened: as it was, and written again as the same one. */
	window_click_word("To: new@example.net");
	CHECK(window_has("Attach..."));
	CHECK(window_has("new@example.net"));
	CHECK(window_has("newest body"));
	window_picture("opened");
	window_for(2600);
	window_field("Subject", "Now");
	window_for(2600);
	count = drafts_of(&a, &list);
	CHECK(count == 3U);
	CHECK(count == 3U && strcmp(list[0].uuid, uuid) == 0 && strcmp(list[0].subject, "Now") == 0);
	mb_drafts_free(list, count);

	window_close();
	receiver_stop();
	test_account_close(&a);
}

/*
 * An account without a folder of drafts; Delete Draft asks; a draft that may
 * have been sent says so and stays so; one that was sent is taken away.
 */
static void
window_delete(
	void)
{
	struct test_account a;
	struct ol_change change;
	struct mb_draft *list;
	char mail[PATH_MAX];
	char uuid[37];
	char sent[37];
	char json[64];
	char incoming[37];
	size_t count;
	int error;

	test_home("w-e8", mail, sizeof(mail));
	drafts_account(&a, mail, "acct-a", 0);
	test_put(&a, a.inbox, "Mail", 1000);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	CHECK(!window_has("Drafts"));

	draft_make(&a, "u@example.net", "Unsure", "u body", 1, uuid);
	draft_make(&a, "s@example.net", "Sent-away", "s body", 0, sent);
	memset(&change, 0, sizeof(change));
	change.op = MB_OP_SEND;
	change.object = strdup("new-1");
	(void)snprintf(json, sizeof(json), "{\"draft\":\"%s\"}", sent);
	error = ol_json_parse(json, strlen(json), &change.patch);
	CHECK(error == 0);
	change.added = 1000;
	incoming[0] = '\0';
	error = ol_incoming_put(a.path, &change, -1, incoming);
	CHECK(error == 0);
	ol_change_clear(&change);
	receiver_notify("acct-a");
	window_for(1500);
	window_look();
	CHECK(window_has("Drafts"));
	window_click_word("Drafts");
	CHECK(window_has("Unsure"));
	CHECK(!window_has("Sent-away"));
	count = drafts_of(&a, &list);
	CHECK(count == 1U && strcmp(list[0].uuid, uuid) == 0);
	mb_drafts_free(list, count);

	/* The warning, which an edit keeps. */
	window_click_word("Unsure");
	CHECK(window_has(ML_UNSURE_TEXT));
	window_picture("unsure");
	window_field("Subject", "!");
	window_for(2600);
	count = drafts_of(&a, &list);
	CHECK(count == 1U && list[0].unsure == 1 && strcmp(list[0].subject, "Unsure!") == 0);
	mb_drafts_free(list, count);

	/* Delete Draft: asked; Cancel keeps it, Delete takes it, and the row goes. */
	window_click_word("Delete Draft");
	CHECK(window_has("Delete this draft?"));
	window_picture("delete");
	window_click_last("Cancel");
	count = drafts_of(&a, &list);
	CHECK(count == 1U);
	mb_drafts_free(list, count);
	window_click_word("Delete Draft");
	window_click_last("Delete");
	window_for(1000);
	window_look();
	count = drafts_of(&a, &list);
	CHECK(count == 0U);
	mb_drafts_free(list, count);
	CHECK(!window_has("Drafts"));
	CHECK(!window_has("Attach..."));

	window_close();
	receiver_stop();
	test_account_close(&a);
}

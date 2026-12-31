/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Works the form of Remote Files' window through the view as a user would:
 * addresses pasted as the server, what the form checks itself, the daemon's
 * refusals, the shared folders, leaving a form with changes, and Connect as
 * Guest.  Then draws its states into pictures, at five widths in the light
 * and dark looks and on glass.  The daemon's client is the fake one.  The
 * form's source is read into this file, so that its state can be looked at.
 *
 *   remotefiles-form-host-test OUTDIR FONT FALLBACK
 */

#include "userland/desktop/remotefiles/form.c"

#include "tests/remotefiles-client-fake.h"
#include "userland/desktop/panes/panes.h"
#include "userland/desktop/remotefiles/view.h"

#include <assert.h>

#define HEIGHT		900
#define WIDEST		1600
#define ALL_SHARES	256U

enum look {
	LOOK_LIGHT,
	LOOK_DARK,
	LOOK_GLASS
};

void keiui_theme_set(unsigned appearance, unsigned accent);
unsigned kl_appearance_get(const struct kl_appearance *appearance);

static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static uint32_t pixels[WIDEST * HEIGHT];
static struct rf_view *view;
static struct rf_form *form;
static const char *out_dir;
static struct rf_view_wish chosen;
static struct rf_client_share listed[ALL_SHARES + 44U];
static int failures;
static int width = 860;
static unsigned appearance = KL_APPEARANCE_LIGHT;
static uint64_t now = 1000000U;

unsigned
kl_appearance_get(const struct kl_appearance *told)
{
	(void)told;
	return appearance;
}

/* Records a check that did not hold. */
static void
check(int ok, const char *what)
{
	if (ok)
		return;
	printf("FAIL: %s\n", what);
	failures++;
}

/* Checks a text against the one expected. */
static void
check_text(const char *got, const char *expected, const char *what)
{
	if (strcmp(got, expected) == 0)
		return;
	printf("FAIL: %s: \"%s\", not \"%s\"\n", what, got, expected);
	failures++;
}

/* Draws one frame and keeps what it says was chosen. */
static void
draw(void)
{
	struct rf_draw frame;
	struct rf_view_wish wish;

	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, (size_t)width, width, HEIGHT) == 0);
	style.canvas = &canvas;
	now += 20000U;
	memset(&frame, 0, sizeof(frame));
	frame.ui = ui;
	frame.style = &style;
	frame.now_us = now;
	rf_view_draw(view, &frame, fake_rf_client(), width, HEIGHT, &wish);
	if (wish.action != RF_VIEW_NOTHING)
		chosen = wish;
}

/* Draws frames until the view has nothing more to show. */
static void
settle(void)
{
	draw();
	draw();
	draw();
}

/* A key to the widgets, then the frames that answer it; forgets the choice before. */
static void
key(uint32_t code)
{
	memset(&chosen, 0, sizeof(chosen));
	now += 1000000U;
	(void)kl_ui_key(ui, code, 1, 0U);
	settle();
}

/* Gives a widget the keyboard. */
static void
focus(uint32_t id, uint32_t index)
{
	kl_ui_set_focus(ui, id, index);
	settle();
}

/* Presses a button with the keyboard. */
static void
press(uint32_t id)
{
	focus(id, 0U);
	key(KL_KEY_ENTER);
}

/* Puts a text in a field. */
static void
put(enum form_field field, const char *value)
{
	kl_field_set(&form->fields[field], value);
	settle();
}

/* Gives the text of a field. */
static const char *
field(enum form_field which)
{
	return form->fields[which].text;
}

/* Starts a view on the fake client as it is now, in one look, and takes its form. */
static void
view_start(int new_width, enum look look)
{
	if (ui != NULL) {
		kl_ui_destroy(ui);
		rf_view_close(view);
	}
	width = new_width;
	appearance = KL_APPEARANCE_LIGHT;
	if (look == LOOK_DARK)
		appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(appearance, 0U);
	style.theme = kl_theme_default();
	style.text = &text;
	style.glass = look == LOOK_GLASS;
	ui = kl_ui_create();
	assert(ui != NULL);
	assert(rf_view_open(&view) == 0);
	rf_view_show_waiting(view, fake_rf_client());
	form = rf_view_form(view);
	memset(&chosen, 0, sizeof(chosen));
	settle();
}

/* Starts a new server's form, SFTP or SMB. */
static void
new_form(int smb)
{
	fake_reset();
	view_start(860, LOOK_LIGHT);
	rf_view_show_new(view);
	settle();
	if (smb)
		press(FORM_ID_TYPE + 1U);
}

/* Types an address in the server's field and leaves it. */
static void
leave_host(const char *value)
{
	focus(FORM_ID_FIELD + FORM_HOST, 0U);
	put(FORM_HOST, value);
	focus(FORM_ID_FIELD + FORM_USER, 0U);
}

/* Fills the sample shared folders. */
static void
sample_shares(void)
{
	size_t index;

	memset(listed, 0, sizeof(listed));
	for (index = 0U; index < ALL_SHARES + 44U; index++)
		(void)snprintf(listed[index].name, sizeof(listed[index].name), "share%03u", (unsigned)index);
	(void)snprintf(listed[0].name, sizeof(listed[0].name), "media");
	(void)snprintf(listed[0].note, sizeof(listed[0].note), "Films and music");
	(void)snprintf(listed[1].name, sizeof(listed[1].name), "documents");
}

/* A server's address pasted whole goes to its fields. */
static void
test_addresses(void)
{
	/* The scheme chooses the protocol and the parts go to their fields. */
	new_form(1);
	leave_host("sftp://host.example");
	check(form->kind == 0U && form->bad == 0U, "sftp url: protocol");
	check_text(field(FORM_HOST), "host.example", "sftp url: host");

	new_form(0);
	leave_host("sftp://alice@host.example:2222/srv/data");
	check_text(field(FORM_HOST), "host.example", "full sftp: host");
	check_text(field(FORM_USER), "alice", "full sftp: user");
	check_text(field(FORM_PORT), "2222", "full sftp: port");
	check_text(field(FORM_FOLDER), "/srv/data", "full sftp: folder");
	check(form->more_open, "full sftp: the port is shown");

	new_form(0);
	leave_host("smb://nas");
	check(form->kind == 1U, "smb url: protocol");
	check_text(field(FORM_HOST), "nas", "smb url: host");

	new_form(0);
	leave_host("smb://DOM;bob@nas:1445/media/films");
	check_text(field(FORM_HOST), "nas", "full smb: host");
	check_text(field(FORM_USER), "bob", "full smb: user");
	check_text(field(FORM_DOMAIN), "DOM", "full smb: domain");
	check_text(field(FORM_PORT), "1445", "full smb: port");
	check_text(field(FORM_SHARE), "media", "full smb: share");
	check_text(field(FORM_FOLDER), "films", "full smb: folder");
	check(form->more_open, "full smb: the options are shown");

	new_form(0);
	leave_host("sftp://[2001:db8::1]:22/");
	check_text(field(FORM_HOST), "2001:db8::1", "ipv6 url: host");
	check_text(field(FORM_PORT), "22", "ipv6 url: port");
	check_text(field(FORM_FOLDER), "/", "ipv6 url: folder");

	new_form(0);
	leave_host("SFTP://Host.Example/a%20b");
	check_text(field(FORM_HOST), "Host.Example", "upper case scheme: host");
	check_text(field(FORM_FOLDER), "/a b", "upper case scheme: folder");

	new_form(0);
	leave_host("smb://user%40corp@nas/share%20one");
	check_text(field(FORM_USER), "user@corp", "encoded: user");
	check_text(field(FORM_SHARE), "share one", "encoded: share");

	new_form(0);
	leave_host("smb://nas/share/");
	check_text(field(FORM_SHARE), "share", "trailing slash: share");
	check_text(field(FORM_FOLDER), "", "trailing slash: folder");

	/* Without a scheme, the chosen protocol reads the address. */
	new_form(0);
	leave_host("alice@host.example:2222");
	check(form->kind == 0U, "no scheme: protocol");
	check_text(field(FORM_HOST), "host.example", "no scheme: host");
	check_text(field(FORM_USER), "alice", "no scheme: user");
	check_text(field(FORM_PORT), "2222", "no scheme: port");

	new_form(0);
	leave_host("[::1]:22");
	check_text(field(FORM_HOST), "::1", "bracketed: host");
	check_text(field(FORM_PORT), "22", "bracketed: port");

	new_form(0);
	leave_host("fe80::1");
	check(form->bad == 0U, "bare ipv6: fine");
	check_text(field(FORM_HOST), "fe80::1", "bare ipv6: kept");

	/* A password in an address is refused and nothing is taken from it. */
	new_form(0);
	leave_host("sftp://alice:secret@host");
	check((form->bad & (1U << FORM_HOST)) != 0U, "password url: refused");
	check_text(form->message, "This server's name cannot be used.", "password url: said");
	check_text(field(FORM_USER), "", "password url: no user");
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_NOTHING, "password url: no connect");
}

/* A kept server's form, through the view's Edit. */
static void
edit_form(const struct rf_registration *entry)
{
	fake_reset();
	view_start(860, LOOK_LIGHT);
	rf_view_show_new(view);
	settle();
	rf_form_show(form, entry);
	settle();
}

/* What the window checks by itself, and what Save and Connect give. */
static void
test_checks(void)
{
	struct rf_registration entry;
	char longer[1024];
	size_t index;

	/* An empty server. */
	new_form(0);
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_NOTHING, "empty: no connect");
	check_text(form->message, "Enter a server.", "empty: said");

	/* A port out of range, and one with blanks around it. */
	put(FORM_HOST, "host");
	put(FORM_PORT, "70000");
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_NOTHING, "port 70000: refused");
	check_text(form->message, "Enter a port from 1 to 65535.", "port 70000: said");
	put(FORM_PORT, "0");
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_NOTHING, "port 0: refused");
	put(FORM_PORT, " 22 ");
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_FORM_CONNECT && chosen.entry.place.port == 22U, "port 22: taken");

	/* A key file must be a full path. */
	put(FORM_KEY_FILE, "keys/id");
	press(FORM_ID_SAVE);
	check(chosen.action == RF_VIEW_NOTHING, "relative key: refused");
	check_text(form->message, "Enter the key file's full path.", "relative key: said");
	put(FORM_KEY_FILE, "/home/a/.ssh/k");
	press(FORM_ID_SAVE);
	check(chosen.action == RF_VIEW_FORM_SAVE, "full key: saved");
	check_text(chosen.entry.key_file, "/home/a/.ssh/k", "full key: kept");
	check(chosen.entry.automatic == 1 && chosen.entry.remember == 1 && chosen.entry.guest == 0, "new: both switches");

	/* SMB: saving needs the shared folder; connecting a new one does not yet. */
	new_form(1);
	put(FORM_HOST, "nas");
	press(FORM_ID_SAVE);
	check(chosen.action == RF_VIEW_NOTHING, "smb save without share: refused");
	check_text(form->message, "Enter the shared folder.", "smb save without share: said");
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_FORM_CONNECT, "smb connect without share: tried");
	check_text(chosen.entry.place.scheme, "smb", "smb connect: scheme");

	/* A value longer than a field stays whole while it is not touched. */
	memset(&entry, 0, sizeof(entry));
	(void)snprintf(entry.id, sizeof(entry.id), "00000000000000a1");
	(void)snprintf(entry.name, sizeof(entry.name), "alpha");
	(void)snprintf(entry.place.scheme, sizeof(entry.place.scheme), "sftp");
	(void)snprintf(entry.place.host, sizeof(entry.place.host), "host");
	entry.place.folder[0] = '/';
	for (index = 1U; index < 700U; index++)
		entry.place.folder[index] = 'f';
	entry.key_file[0] = '/';
	for (index = 1U; index < 900U; index++)
		entry.key_file[index] = 'k';
	entry.guest = 1;
	edit_form(&entry);
	check(form->more_open, "edit: the key file is shown");
	press(FORM_ID_SAVE);
	check(chosen.action == RF_VIEW_FORM_SAVE, "long: saved");
	check_text(chosen.entry.place.folder, entry.place.folder, "long: folder whole");
	check_text(chosen.entry.key_file, entry.key_file, "long: key whole");
	check_text(chosen.id, "00000000000000a1", "long: the same server");
	check(chosen.entry.guest == 1, "guest: kept with the same server and user");

	/* A touched one is what the field holds; another user is no guest. */
	(void)snprintf(longer, sizeof(longer), "/short");
	put(FORM_FOLDER, longer);
	put(FORM_USER, "carol");
	press(FORM_ID_SAVE);
	check_text(chosen.entry.place.folder, "/short", "touched: folder");
	check_text(chosen.entry.key_file, entry.key_file, "touched: key still whole");
	check(chosen.entry.guest == 0, "guest: dropped with another user");

	/* A kept server does not change its protocol, nor shows the two switches. */
	check(!form->loaded_automatic && !form->automatic, "edit: switches from the registration");
	leave_host("smb://host/x");
	check(form->kind == 0U && (form->bad & (1U << FORM_HOST)) != 0U, "edit: other protocol refused");
}

/* Takes a test's word with the fields as they are. */
static void
fail_word(const char *word, const char *detail)
{
	struct rf_client_result result;

	memset(&result, 0, sizeof(result));
	(void)snprintf(result.word, sizeof(result.word), "%s", word);
	(void)snprintf(result.detail, sizeof(result.detail), "%s", detail);
	rf_form_busy(form, 1);
	rf_form_failed(form, &result);
	settle();
}

/* Takes an errno with the field it names. */
static void
fail_errno(int error, const char *word)
{
	struct rf_client_result result;

	memset(&result, 0, sizeof(result));
	result.error = error;
	(void)snprintf(result.word, sizeof(result.word), "%s", word);
	rf_form_busy(form, 1);
	rf_form_failed(form, &result);
	settle();
}

/* Every word of a test and every errno says its sentence. */
static void
test_failures(void)
{
	static const struct {
		const char *word;
		const char *said;
	} smb[] = {
		{ "name", "The server \"nas\" could not be found." },
		{ "refused", "\"nas\" does not accept connections on port 445." },
		{ "route", "\"nas\" cannot be reached. Check the network." },
		{ "slow", "\"nas\" is not answering." },
		{ "password", "The user name or the password is not right." },
		{ "method", "\"nas\" does not offer a way to sign in that this computer knows." },
		{ "key-changed", "The key of \"nas\" is not the one seen before. Someone may be posing as it, or it was set up again." },
		{ "share", "\"nas\" has no shared folder named \"media\"." },
		{ "version", "\"nas\" is too old. SMB 2.1 or later is needed." },
		{ "folder", "The folder is not there." },
		{ "guest", "nas does not know the name \"bob\", but it lets guests in." },
		{ "access", "The server does not let you open this folder." },
		{ "occupied", "\"~/Servers/box\" is not empty, so the server cannot be shown there." },
		{ "many", "Too many servers are connected already." },
		{ "no-files", "The connection did not work." },
		{ "lost", "The connection to \"nas\" ended." },
		{ "mount", "The server could not be shown as a folder." },
		{ "zzz", "The connection did not work." },
		{ "canceled", "" }
	};
	static const struct {
		const char *word;
		enum form_field field;
		const char *said;
	} fields[] = {
		{ "host", FORM_HOST, "This server's name cannot be used." },
		{ "user", FORM_USER, "This user name cannot be used." },
		{ "domain", FORM_DOMAIN, "This user name cannot be used." },
		{ "place", FORM_SHARE, "This folder cannot be used." },
		{ "folder", FORM_FOLDER, "This folder cannot be used." },
		{ "key_file", FORM_KEY_FILE, "Enter the key file's full path." },
		{ "port", FORM_PORT, "Enter a port from 1 to 65535." },
		{ "name", FORM_NAME, "This name cannot be used." }
	};
	static const char *const hidden[] = { "access", "share", "folder", "no-files" };
	char expected[256];
	size_t index;

	/* The words, for an SMB server with its fields filled. */
	new_form(1);
	put(FORM_HOST, "nas");
	put(FORM_USER, "bob");
	put(FORM_SHARE, "media");
	put(FORM_NAME, "box");
	for (index = 0U; index < sizeof(smb) / sizeof(smb[0]); index++) {
		fail_word(smb[index].word, "");
		check_text(form->message, smb[index].said, smb[index].word);
		check(!form->busy, "the form is free again");
	}

	/* A guest's sentence comes with the offer; the server's words lose the head said already. */
	fail_word("guest", "guest: STATUS_LOGON_FAILURE");
	check(form->guest_offered, "guest: offered");
	check_text(form->detail, "STATUS_LOGON_FAILURE", "guest: detail");
	fail_word("lost", "lost: 104");
	check_text(form->detail, "lost: 104", "another head stays");
	check(!form->guest_offered, "guest: not offered after another word");
	press(FORM_ID_DETAILS);
	check(form->detail_open, "details open");

	/* A server that does not list its folders has the folder typed. */
	for (index = 0U; index < sizeof(hidden) / sizeof(hidden[0]); index++) {
		put(FORM_SHARE, "");
		fail_word(hidden[index], "");
		check_text(form->message, "This server does not show its shared folders. Type the name.", hidden[index]);
	}

	/* The words of SFTP alone. */
	new_form(0);
	put(FORM_HOST, "nas");
	fail_word("version", "");
	check_text(form->message, "\"nas\" and this computer have no way to connect in common.", "sftp version");
	fail_word("no-files", "");
	check_text(form->message, "\"nas\" does not offer its files over SFTP.", "sftp no-files");
	fail_word("refused", "");
	check_text(form->message, "\"nas\" does not accept connections on port 22.", "sftp refused");

	/* The errnos. */
	fail_errno(ETIMEDOUT, "");
	check_text(form->message, "Remote Files did not start.", "timed out");
	fail_errno(EEXIST, "name");
	check_text(form->message, "Another server has this name.", "exists");
	check((form->bad & (1U << FORM_NAME)) != 0U, "exists: the name");
	fail_errno(ENOSPC, "");
	check_text(form->message, "No more than 32 servers can be kept.", "no room");
	for (index = 0U; index < sizeof(fields) / sizeof(fields[0]); index++) {
		fail_errno(EINVAL, fields[index].word);
		check_text(form->message, fields[index].said, fields[index].word);
		check(form->bad == (1U << fields[index].field), "one field is marked");
	}
	(void)snprintf(expected, sizeof(expected), "It could not be done: %s", strerror(EINVAL));
	fail_errno(EINVAL, "guest");
	check_text(form->message, expected, "a word of no field");
	(void)snprintf(expected, sizeof(expected), "It could not be done: %s", strerror(EIO));
	fail_errno(EIO, "");
	check_text(form->message, expected, "another errno");
}

/* Connect as Guest goes on as a guest until a field changes. */
static void
test_guest(void)
{
	new_form(1);
	put(FORM_HOST, "nas");
	put(FORM_USER, "bob");
	put(FORM_SHARE, "media");
	fail_word("guest", "");
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_FORM_CONNECT && chosen.entry.guest == 1, "guest: connects as a guest");

	/* A change by the user's keys takes the offer back. */
	focus(FORM_ID_FIELD + FORM_USER, 0U);
	key(KL_KEY_BACKSPACE);
	check_text(field(FORM_USER), "bo", "guest: the user changed");
	check(!form->guest_offered, "guest: the offer is gone");
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_FORM_CONNECT && chosen.entry.guest == 0, "guest: connects as the user");
}

/* The password is copied out and wiped. */
static void
test_password(void)
{
	char password[KL_FIELD_MAX];
	size_t index;
	int zero;

	new_form(0);
	check(rf_form_take_password(form, password, sizeof(password)) == 0, "no password");
	put(FORM_PASSWORD, "pw123456");
	check(rf_form_take_password(form, password, sizeof(password)) == 1, "a password");
	check_text(password, "pw123456", "the password");
	explicit_bzero(password, sizeof(password));
	rf_form_wipe(form);
	zero = 1;
	for (index = 0U; index < sizeof(form->fields[FORM_PASSWORD].text); index++) {
		if (form->fields[FORM_PASSWORD].text[index] != '\0')
			zero = 0;
	}
	check(zero && form->fields[FORM_PASSWORD].length == 0U, "wiped");
}

/* A busy form stops what it began. */
static void
test_busy(void)
{
	struct rf_registration entry;

	new_form(0);
	put(FORM_HOST, "host");
	rf_form_busy(form, 1);
	settle();
	press(FORM_ID_CANCEL);
	check(chosen.action == RF_VIEW_FORM_STOP, "busy: cancel stops");

	memset(&entry, 0, sizeof(entry));
	(void)snprintf(entry.id, sizeof(entry.id), "00000000000000b1");
	(void)snprintf(entry.name, sizeof(entry.name), "beta");
	(void)snprintf(entry.place.scheme, sizeof(entry.place.scheme), "sftp");
	(void)snprintf(entry.place.host, sizeof(entry.place.host), "host");
	edit_form(&entry);
	rf_form_busy(form, 1);
	settle();
	press(FORM_ID_CANCEL);
	check(chosen.action == RF_VIEW_FORM_STOP && strcmp(chosen.id, "00000000000000b1") == 0, "busy: cancel names the server");
}

/* The shared folders a test listed. */
static void
test_shares(void)
{
	static const size_t counts[] = { 0U, 1U, 6U, 7U, 256U, 300U };
	char what[64];
	size_t at;
	size_t kept;

	sample_shares();
	for (at = 0U; at < sizeof(counts) / sizeof(counts[0]); at++) {
		new_form(1);
		put(FORM_HOST, "nas");
		rf_form_shares(form, listed, counts[at], counts[at] > ALL_SHARES);
		settle();
		kept = counts[at];
		if (kept > ALL_SHARES)
			kept = ALL_SHARES;
		(void)snprintf(what, sizeof(what), "%u shares", (unsigned)counts[at]);
		check(!form->reveal_shares, what);
		check(form->share_count == kept, what);
		check(rf_form_signed_in(form) == 1, what);
		if (kept == 0U) {
			check_text(form->message, "This server does not show its shared folders. Type the name.", what);
			continue;
		}

		/* Down picks the first, End the last; Enter connects with it. */
		focus(FORM_ID_SHARES, 0xffffffffU);
		key(KL_KEY_DOWN);
		check_text(field(FORM_SHARE), "media", what);
		key(KL_KEY_END);
		check_text(field(FORM_SHARE), listed[kept - 1U].name, what);
		key(KL_KEY_ENTER);
		check(chosen.action == RF_VIEW_FORM_CONNECT, what);
		check_text(chosen.entry.place.place, listed[kept - 1U].name, what);
	}

	/* The folder is asked for once they were listed. */
	new_form(1);
	put(FORM_HOST, "nas");
	rf_form_shares(form, listed, 6U, 0);
	settle();
	press(FORM_ID_CONNECT);
	check(chosen.action == RF_VIEW_NOTHING, "listed: no connect without a folder");
	check_text(form->message, "Enter the shared folder.", "listed: asked");

	/* Another server drops the list. */
	put(FORM_HOST, "other");
	check(form->share_count == 0U && rf_form_signed_in(form) == 0, "another host: dropped");
	rf_form_shares(form, listed, 6U, 0);
	settle();
	put(FORM_USER, "bob");
	check(rf_form_signed_in(form) == 0, "another user: dropped");
	rf_form_shares(form, listed, 6U, 0);
	settle();
	put(FORM_PORT, "1445");
	check(rf_form_signed_in(form) == 0, "another port: dropped");
}

/* Where the user goes while the form has changes. */
enum target {
	TARGET_OTHER,		/* another server */
	TARGET_BACK,		/* the back button of a narrow window */
	TARGET_ESC,
	TARGET_CLOSE		/* the window's close */
};

/* Starts a new form with a change and goes somewhere. */
static void
go_away(enum target target)
{
	fake_reset();
	(void)fake_server("00000000000000a1", "alpha", "off", "");
	(void)fake_server("00000000000000b1", "beta", "off", "");
	view_start(target == TARGET_BACK ? 340 : 860, LOOK_LIGHT);
	rf_view_show_new(view);
	settle();
	put(FORM_HOST, "typed.example");
	put(FORM_PASSWORD, "pw123456");
	switch (target) {
	case TARGET_OTHER:
		rf_view_show(view, "00000000000000b1");
		settle();
		break;
	case TARGET_BACK:
		now += 1000000U;
		(void)kl_ui_pointer_motion(ui, 38, 38);
		(void)kl_ui_pointer_button(ui, 1, now);
		(void)kl_ui_pointer_button(ui, 0, now);
		settle();
		break;
	case TARGET_ESC:
		focus(FORM_ID_FIELD + FORM_HOST, 0U);
		key(KL_KEY_ESC);
		break;
	case TARGET_CLOSE:
		check(rf_view_leave(view) == 0, "close: asked first");
		settle();
		break;
	}
}

/* Leaving a form with changes: Discard goes on, Cancel keeps the form and forgets where to. */
static void
test_leaving(void)
{
	enum target target;
	char what[64];

	for (target = TARGET_OTHER; target <= TARGET_CLOSE; target++) {
		/* Discard goes where the user was going. */
		go_away(target);
		(void)snprintf(what, sizeof(what), "leave %u, discard", (unsigned)target);
		check(form->asking, what);
		key(KL_KEY_ENTER);
		check(!form->asking, what);
		check(form->fields[FORM_PASSWORD].length == 0U, what);
		press(FORM_ID_SAVE);
		check(chosen.action == RF_VIEW_NOTHING, what);
		if (target == TARGET_OTHER) {
			rf_view_key(view, fake_rf_client(), &(struct kl_event){ .kind = KL_EVENT_KEY, .code = KL_KEY_DELETE }, &chosen);
			check(chosen.action == RF_VIEW_REMOVE && strcmp(chosen.id, "00000000000000b1") == 0, what);
		}
		check(rf_view_left(view) == (target == TARGET_CLOSE), what);

		/* Cancel keeps it, with what was typed. */
		go_away(target);
		(void)snprintf(what, sizeof(what), "leave %u, keep", (unsigned)target);
		key(KL_KEY_ESC);
		check(!form->asking, what);
		check_text(field(FORM_HOST), "typed.example", what);
		press(FORM_ID_SAVE);
		check(chosen.action == RF_VIEW_FORM_SAVE, what);

		/* The destination is forgotten: leaving later goes back, and no window closes. */
		press(FORM_ID_CANCEL);
		check(!rf_view_left(view), what);
	}
}

/* Writes the canvas as a PPM picture, what is clear shown over a blue ground. */
static void
write_picture(const char *name)
{
	char path[2048];
	FILE *file;
	uint32_t pixel;
	uint32_t alpha;
	uint32_t ground;
	uint32_t value;
	int shift;
	int x;
	int y;

	(void)snprintf(path, sizeof(path), "%s/%s.ppm", out_dir, name);
	file = fopen(path, "wb");
	assert(file != NULL);
	fprintf(file, "P6\n%d %d\n255\n", width, HEIGHT);
	for (y = 0; y < HEIGHT; y++) {
		for (x = 0; x < width; x++) {
			pixel = pixels[y * width + x];
			alpha = pixel >> 24;
			ground = 0x5a7a9aU;
			for (shift = 16; shift >= 0; shift -= 8) {
				value = ((pixel >> shift) & 0xffU) + (((ground >> shift) & 0xffU) * (255U - alpha)) / 255U;
				if (value > 255U)
					value = 255U;
				fputc((int)value, file);
			}
		}
	}
	assert(fclose(file) == 0);
}

/* The form's states at every width in every look. */
static void
test_pictures(void)
{
	static const int widths[] = { 340, 679, 680, 860, 1600 };
	static const char *const looks[] = { "light", "dark", "glass" };
	struct rf_registration entry;
	char name[128];
	size_t at;
	int look;

	sample_shares();
	for (look = 0; look < 3; look++) {
		for (at = 0U; at < sizeof(widths) / sizeof(widths[0]); at++) {
			/* A new SMB server with its folders listed. */
			fake_reset();
			view_start(widths[at], (enum look)look);
			rf_view_show_new(view);
			settle();
			press(FORM_ID_TYPE + 1U);
			put(FORM_HOST, "nas.example");
			put(FORM_USER, "bob");
			put(FORM_PASSWORD, "pw123456");
			put(FORM_SHARE, "documents");
			rf_form_shares(form, listed, 8U, 1);
			kl_ui_clear_focus(ui);
			settle();
			(void)snprintf(name, sizeof(name), "form-%d-%s-shares", widths[at], looks[look]);
			write_picture(name);

			/* A refused guest with the server's words open, and More Options. */
			fail_word("guest", "guest: STATUS_LOGON_FAILURE (the server refused the name)");
			press(FORM_ID_DETAILS);
			press(FORM_ID_MORE);
			kl_ui_clear_focus(ui);
			kl_scroll_move_to(&form->scroll, 0.0, 10000.0, 0, now);
			settle();
			(void)snprintf(name, sizeof(name), "form-%d-%s-guest", widths[at], looks[look]);
			write_picture(name);
		}

		/* A test's question in the form's card. */
		for (at = 0U; at < sizeof(widths) / sizeof(widths[0]); at++) {
			fake_reset();
			view_start(widths[at], (enum look)look);
			rf_view_show_new(view);
			settle();
			put(FORM_HOST, "files.example");
			put(FORM_USER, "bob");
			rf_form_busy(form, 1);
			fake_client.question_count = 1U;
			memset(&fake_client.questions[0], 0, sizeof(fake_client.questions[0]));
			fake_client.questions[0].number = 1U;
			(void)snprintf(fake_client.questions[0].name, sizeof(fake_client.questions[0].name), "files.example");
			fake_client.questions[0].kind = RF_ASK_PASSWORD;
			(void)snprintf(fake_client.questions[0].subject, sizeof(fake_client.questions[0].subject), "bob@files.example");
			kl_ui_clear_focus(ui);
			settle();
			(void)snprintf(name, sizeof(name), "form-%d-%s-card", widths[at], looks[look]);
			write_picture(name);
		}

		/* A kept SFTP server busy connecting, and the question about changes. */
		memset(&entry, 0, sizeof(entry));
		(void)snprintf(entry.id, sizeof(entry.id), "00000000000000a1");
		(void)snprintf(entry.name, sizeof(entry.name), "alpha");
		(void)snprintf(entry.place.scheme, sizeof(entry.place.scheme), "sftp");
		(void)snprintf(entry.place.host, sizeof(entry.place.host), "alpha.example");
		(void)snprintf(entry.key_file, sizeof(entry.key_file), "/home/kei/.ssh/id_ed25519");
		fake_reset();
		view_start(860, (enum look)look);
		rf_view_show_new(view);
		settle();
		rf_form_show(form, &entry);
		rf_form_busy(form, 1);
		kl_ui_clear_focus(ui);
		settle();
		(void)snprintf(name, sizeof(name), "form-860-%s-busy", looks[look]);
		write_picture(name);
		rf_form_busy(form, 0);
		put(FORM_HOST, "beta.example");
		(void)rf_form_leave(form);
		settle();
		(void)snprintf(name, sizeof(name), "form-860-%s-asking", looks[look]);
		write_picture(name);
	}
}

int
main(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: remotefiles-form-host-test OUTDIR FONT FALLBACK\n");
		return 2;
	}
	out_dir = argv[1];
	assert(kl_text_open(&text, argv[2], argv[3]) == 0);

	test_addresses();
	test_checks();
	test_failures();
	test_guest();
	test_password();
	test_busy();
	test_shares();
	test_leaving();
	test_pictures();

	kl_ui_destroy(ui);
	rf_view_close(view);
	kl_canvas_release(&canvas);
	kl_text_close(&text);
	if (failures != 0) {
		printf("remotefiles-form: FAIL (%d)\n", failures);
		return 1;
	}
	printf("remotefiles-form: PASS\n");
	return 0;
}

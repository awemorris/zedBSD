/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test that every password and PIN field in Settings carries its secret
 * mark before its first frame is drawn, so a key typed before a draw never
 * enters the widgets' ordinary text input state or surrounding text.
 *
 * Run by tests/settings-secret-fields-host-test.sh.
 */

#include "settings.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

/* Control indices from page-network.c and page-remote-desktop.c. */
#define TEST_NETWORK_KEY_SHOW	6
#define TEST_NETWORK_AP_FIRST	100
#define TEST_RDP_PASSWORD_FIELD	2

/* Key code for typing the letter 'a'. */
#define TEST_KEY_A		30U

/* Application state, font handle, and check counters for the test cases. */
static struct se_app test_app;
static struct kl_text test_text;
static unsigned test_checks;
static unsigned test_failures;

static void check(int passed, const char *what);
static void make_key_event(struct se_event *event, uint32_t key);
static void case_dialog_secret_before_draw(void);
static void case_admin_secret_before_draw(void);
static void case_network_key_secret_before_draw(void);
static void case_rdp_password_secret_before_draw(void);

/*
 * Runs all secret-field initialization checks for Settings.
 */
int
main(void)
{
	int opened;

	/* Opens Settings' shared widget input without a display server. */
	memset(&test_text, 0, sizeof(test_text));
	opened = se_fields_open(&test_text);
	check(opened == 0, "settings fields input opens");
	if (opened != 0)
		return 1;

	/* Checks each secret field path before any draw occurs. */
	case_dialog_secret_before_draw();
	case_admin_secret_before_draw();
	case_network_key_secret_before_draw();
	case_rdp_password_secret_before_draw();

	/* Releases the shared widget input. */
	se_fields_close();

	/* Reports the summary and exit status. */
	fprintf(stderr, "settings-secret-fields-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Counts a check and prints a failure line when it does not hold. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;

	/* Records a failed assertion. */
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* Builds a key-press event for one printable key. */
static void
make_key_event(
	struct se_event *event,
	uint32_t key)
{
	/* Populates a pressed key event at an arbitrary timestamp. */
	memset(event, 0, sizeof(*event));
	event->type = SE_EVENT_KEY;
	event->pressed = 1;
	event->key = key;
	event->time = 100U;
}

/* Checks that a dialog secret field is marked secret immediately on setup. */
static void
case_dialog_secret_before_draw(void)
{
	struct se_event key;
	struct kl_rect caret;
	struct kl_ui *ui;
	int wanted;
	int secret;

	/* Reuses field slot 0 after an ordinary text field step. */
	memset(&test_app, 0, sizeof(test_app));
	se_dialog_open(&test_app, NULL, NULL);
	se_dialog_step(&test_app, "Name", 1U, 2U, "", "Next", 0);
	se_dialog_field(&test_app, "Name", "", SE_FIELD_TEXT, 0U);
	make_key_event(&key, TEST_KEY_A);
	(void)se_dialog_key(&test_app, &key);

	/* Moves to a secret field step and types before any frame draws. */
	se_dialog_step(&test_app, "Password", 2U, 2U, "", "Save", 0);
	se_dialog_field(&test_app, "Password", "", SE_FIELD_SECRET, 0U);
	check(test_app.dialog.fields[0].secret == 1, "dialog secret field has secret flag before draw");
	check(test_app.dialog.fields[0].plain == 0, "dialog secret field is not plain before draw");
	(void)se_dialog_key(&test_app, &key);

	/* Verifies widget text input reports secret and never ordinary text. */
	ui = se_fields_ui();
	wanted = kl_ui_text_wanted(ui, &caret);
	secret = kl_ui_text_secret(ui, &caret);
	check(wanted == 0, "dialog secret key before draw does not request ordinary text");
	check(secret == 1, "dialog secret key before draw reports a secret field");
	se_dialog_close(&test_app);
}

/* Checks that admin password fields are marked secret when wiped for a new flow. */
static void
case_admin_secret_before_draw(void)
{
	struct se_event key;
	struct kl_rect caret;
	struct kl_ui *ui;
	int wanted;
	int secret;
	int used;

	/* Wipes the admin fields as admin_start does before drawing. */
	memset(&test_app, 0, sizeof(test_app));
	se_users_admin_wipe(&test_app.users);
	check(test_app.users.admin_fields[SE_ADMIN_PASSWORD].secret == 1, "admin new-password field has secret flag after wipe");
	check(test_app.users.admin_fields[SE_ADMIN_PIN].secret == 1, "admin new-PIN field has secret flag after wipe");
	check(test_app.users.admin_fields[SE_ADMIN_YOURS].secret == 1, "admin own-password field has secret flag after wipe");
	check(test_app.users.admin_fields[SE_ADMIN_NAME].secret == 0, "admin name field is not secret");
	check(test_app.users.admin_fields[SE_ADMIN_NAME].plain == 1, "admin name field is plain");

	/* Types into the focused admin password field before drawing. */
	test_app.users.admin_mode = SE_ADMIN_RESET;
	test_app.users.keyboard = SE_USERS_KEYBOARD_ADMIN;
	test_app.users.admin_focus = SE_ADMIN_PASSWORD;
	make_key_event(&key, TEST_KEY_A);
	used = se_users_admin_key(&test_app, &key);
	check(used == 1, "admin password field accepts a key before draw");

	/* Verifies widget text input reports secret and never ordinary text. */
	ui = se_fields_ui();
	wanted = kl_ui_text_wanted(ui, &caret);
	secret = kl_ui_text_secret(ui, &caret);
	check(wanted == 0, "admin password key before draw does not request ordinary text");
	check(secret == 1, "admin password key before draw reports a secret field");
}

/* Checks that opening the Wi-Fi key form marks the field secret before draw. */
static void
case_network_key_secret_before_draw(void)
{
	struct se_event key;
	struct kl_rect caret;
	struct kl_ui *ui;
	int wanted;
	int secret;
	int used;

	/* Opens the key line for one secured access point. */
	memset(&test_app, 0, sizeof(test_app));
	test_app.network.scan_count = 1U;
	(void)snprintf(test_app.network.scan[0].ssid, sizeof(test_app.network.scan[0].ssid), "OfficeWiFi");
	test_app.network.scan[0].secured = 1;
	se_network_press(&test_app, TEST_NETWORK_AP_FIRST);
	check(test_app.network.key.secret == 1, "network key field has secret flag when opened");
	check(test_app.network.key.plain == 0, "network key field is not plain when opened");

	/* Types into the Wi-Fi key field before any frame draws. */
	make_key_event(&key, TEST_KEY_A);
	used = se_network_key(&test_app, &key);
	check(used == 1, "network key field accepts a key before draw");

	/* Verifies widget text input reports secret and never ordinary text. */
	ui = se_fields_ui();
	wanted = kl_ui_text_wanted(ui, &caret);
	secret = kl_ui_text_secret(ui, &caret);
	check(wanted == 0, "network key before draw does not request ordinary text");
	check(secret == 1, "network key before draw reports a secret field");

	/* Toggling Show and Hide keeps secret and plain synchronized. */
	se_network_press(&test_app, TEST_NETWORK_KEY_SHOW);
	check(test_app.network.key.secret == 0 && test_app.network.key.plain == 1, "network key becomes plain when shown");
	se_network_press(&test_app, TEST_NETWORK_KEY_SHOW);
	check(test_app.network.key.secret == 1 && test_app.network.key.plain == 0, "network key becomes secret again when hidden");
}

/* Checks that the Remote Desktop password field is marked secret before draw. */
static void
case_rdp_password_secret_before_draw(void)
{
	struct se_event key;
	struct kl_rect caret;
	struct kl_ui *ui;
	int dummy_system;
	int wanted;
	int secret;
	int used;

	/* Focuses the Remote Desktop password field without drawing first. */
	memset(&test_app, 0, sizeof(test_app));
	dummy_system = 0;
	test_app.system = (struct kl_system *)&dummy_system;
	se_remote_desktop_press(&test_app, TEST_RDP_PASSWORD_FIELD);
	check(test_app.remote_desktop.password.secret == 1, "remote desktop password field has secret flag on focus");

	/* Types into the password field before any draw. */
	make_key_event(&key, TEST_KEY_A);
	used = se_remote_desktop_key(&test_app, &key);
	check(used == 1, "remote desktop password field accepts a key before draw");

	/* Verifies widget text input reports secret and never ordinary text. */
	ui = se_fields_ui();
	wanted = kl_ui_text_wanted(ui, &caret);
	secret = kl_ui_text_secret(ui, &caret);
	check(wanted == 0, "remote desktop password key before draw does not request ordinary text");
	check(secret == 1, "remote desktop password key before draw reports a secret field");
}

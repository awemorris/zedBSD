/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What remotefilesd (daemon-main.c) is linked with in
 * tests/remote-command-host-test.sh: the protocols are the fake server of
 * tests/remote-backend-fake.c behind questions, the secret store is a
 * directory of files, there is no compositor and no translation, and the number of files a mount
 * has open is read from $HOME/busy.  The kernel is tests/cloud-kernel-fake.c.
 *
 * Hosts:  open...    no question.
 *         secret...  asks for a password; "swordfish" is right, three tries.
 *         newkey...  asks whether to take a new key.
 *         err-WORD   fails to open with the errno of that word (refused,
 *                    password; guest on SMB).
 *
 * The scheme "smb" asks as above and then lists shared folders, by a part of
 * the host name: empty (none), deny (EACCES), cannot (EOPNOTSUPP), wide (a
 * Japanese name), long (a long name), many (12), more (257), lock (one that
 * may not be opened), else Documents and Photos.  Each SMB connection is noted
 * in $HOME/opens with the share it was opened for.
 */

#include "userland/desktop/remotefiles/backends.h"
#include "userland/desktop/remotefiles/mount.h"

#include "tests/remote-backend-fake.h"

#include <keiland/keiland_secret.h>
#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <keiland/keiland_tr.h>
#include <wayland-client.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PASSWORD	"swordfish"

static struct rf_backend command_backend;
static struct rf_backend command_share_backend;
static char command_share_host[256];
static char command_hosts[64][64];
static int command_host_count;

static void secret_path(const char *label, char *path);
static int command_open_server(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
static int command_password(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, struct rf_question *question);
static void steady(struct rf_info *info);
static int command_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
static int command_open_share(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
static void command_share_abilities(void *server, struct rf_abilities *abilities);
static int command_browse(void *server, struct rf_call *call, int (*each)(void *context, const char *name, const char *note), void *context);

/* The protocols of the test: the fake server behind questions, as SFTP and as SMB. */
const struct rf_backend *
rf_backend_find(
	const char *scheme)
{
	if (strcmp(scheme, "smb") == 0) {
		command_share_backend = rf_fake_backend;
		command_share_backend.scheme = "smb";
		command_share_backend.open = command_open_share;
		command_share_backend.look = command_look;
		command_share_backend.abilities = command_share_abilities;
		command_share_backend.browse = command_browse;
		return &command_share_backend;
	}
	if (strcmp(scheme, "sftp") != 0)
		return NULL;
	command_backend = rf_fake_backend;
	command_backend.scheme = "sftp";
	command_backend.open = command_open_server;
	command_backend.look = command_look;
	return &command_backend;
}

/* The secret store: one file for each label. */
static void
secret_path(
	const char *label,
	char *path)
{
	unsigned long long hash;
	const char *at;

	hash = 1469598103934665603ULL;
	for (at = label; *at != '\0'; at++)
		hash = (hash ^ (unsigned char)*at) * 1099511628211ULL;
	snprintf(path, PATH_MAX, "%s/secrets/%016llx", getenv("HOME"), hash);
}

int
kl_secret_save(
	const char *label,
	const void *secret,
	size_t size)
{
	char path[PATH_MAX];
	FILE *file;

	secret_path(label, path);
	file = fopen(path, "w");
	if (file == NULL)
		return EIO;
	fwrite(secret, 1, size, file);
	fclose(file);
	return 0;
}

int
kl_secret_load(
	const char *label,
	void *secret,
	size_t *size)
{
	char path[PATH_MAX];
	FILE *file;
	size_t length;

	secret_path(label, path);
	file = fopen(path, "r");
	if (file == NULL)
		return ENOENT;
	length = fread(secret, 1, *size, file);
	fclose(file);
	if (length == 0)
		return ENOENT;
	*size = length;
	return 0;
}

int
kl_secret_erase(
	const char *label)
{
	return kl_secret_save(label, "", 0);
}

/* The mount's count of open files. */
unsigned __wrap_rf_mount_busy(struct rf_mount *mount);

unsigned
__wrap_rf_mount_busy(
	struct rf_mount *mount)
{
	char path[PATH_MAX];
	char text[32];
	FILE *file;
	size_t length;

	(void)mount;
	snprintf(path, sizeof(path), "%s/busy", getenv("HOME"));
	file = fopen(path, "r");
	if (file == NULL)
		return 0U;
	length = fread(text, 1, sizeof(text) - 1U, file);
	fclose(file);
	text[length] = '\0';
	return (unsigned)atoi(text);
}

/* Asks as the host name says, then opens the fake server. */
static int
command_open_server(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	void **server)
{
	struct rf_question question;
	struct rf_answer answer;
	char subject[512];
	int index;
	int error;

	if (strcmp(target->host, "err-refused") == 0)
		return ECONNREFUSED;
	/* A refusal that comes late enough for a list to be read before it. */
	if (strcmp(target->host, "err-slow") == 0) {
		(void)usleep(1000000);
		snprintf(call->detail, sizeof(call->detail), "password: no");
		return EPERM;
	}
	if (strcmp(target->host, "err-password") == 0) {
		snprintf(call->detail, sizeof(call->detail), "password: no");
		return EPERM;
	}

	/* The fake server's files are made at its first connection. */
	for (index = 0; index < command_host_count; index++) {
		if (strcmp(command_hosts[index], target->host) == 0)
			break;
	}
	if (index == command_host_count && command_host_count < 64) {
		snprintf(command_hosts[command_host_count++], 64, "%s", target->host);
		rf_fake_reset(target->host);
		rf_fake_put(target->host, "docs/a.txt", "hello", 5, 0644, 1700000000);
	}

	snprintf(subject, sizeof(subject), "tester@%s", target->host);
	memset(&question, 0, sizeof(question));
	question.subject = subject;
	if (strncmp(target->host, "secret", 6) == 0) {
		question.kind = RF_ASK_PASSWORD;
		question.detail = "Password:";
		error = command_password(target, asker, call, &question);
		if (error != 0)
			return error;
	} else if (strncmp(target->host, "newkey", 6) == 0) {
		question.kind = RF_ASK_NEW_KEY;
		question.detail = "ED25519 SHA256:abc";
		memset(&answer, 0, sizeof(answer));
		error = asker->ask(asker->context, &question, &answer);
		if (error != 0)
			return error;
		if (answer.yes == 0)
			return ECANCELED;
	}

	return rf_fake_backend.open(target, asker, call, server);
}

/* Three tries at a password. */
static int
command_password(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	struct rf_question *question)
{
	struct rf_answer answer;
	int attempt;
	int error;
	int same;

	(void)target;
	for (attempt = 0; attempt < 3; attempt++) {
		memset(&answer, 0, sizeof(answer));
		question->again = attempt > 0;
		error = asker->ask(asker->context, question, &answer);
		if (error != 0)
			return error;
		same = strcmp(answer.secret, PASSWORD);
		explicit_bzero(&answer, sizeof(answer));
		if (same == 0)
			return 0;
	}

	snprintf(call->detail, sizeof(call->detail), "password: wrong");
	return EPERM;
}

/* Notes the connection, then opens as the SFTP server does; the share "Locked" may not be opened. */
static int
command_open_share(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	void **server)
{
	char path[PATH_MAX];
	FILE *file;

	snprintf(command_share_host, sizeof(command_share_host), "%s", target->host);
	snprintf(path, sizeof(path), "%s/opens", getenv("HOME"));
	file = fopen(path, "a");
	if (file != NULL) {
		fprintf(file, "open %s [%s]\n", target->host, target->place);
		fclose(file);
	}

	if (strcmp(target->host, "err-guest") == 0) {
		snprintf(call->detail, sizeof(call->detail), "guest: x");
		return EPERM;
	}
	if (strcmp(target->place, "Locked") == 0)
		return EACCES;

	return command_open_server(target, asker, call, server);
}

static void
command_share_abilities(
	void *server,
	struct rf_abilities *abilities)
{
	rf_fake_backend.abilities(server, abilities);
	abilities->can |= RF_CAN_BROWSE;
}

static int
command_browse(
	void *server,
	struct rf_call *call,
	int (*each)(void *context, const char *name, const char *note),
	void *context)
{
	char name[64];
	int count;
	int index;
	int error;

	(void)server;
	(void)call;
	if (strstr(command_share_host, "empty") != NULL)
		return 0;
	if (strstr(command_share_host, "deny") != NULL)
		return EACCES;
	if (strstr(command_share_host, "cannot") != NULL)
		return EOPNOTSUPP;
	if (strstr(command_share_host, "wide") != NULL) {
		error = each(context, "\xe5\x86\x99\xe7\x9c\x9f", "family");
		if (error == 0)
			error = each(context, "es\x1b[31m", "not shown");
		if (error == 0)
			error = each(context, "Music", "x\x1b]0;y\x07\xc2\x9b");
		return error;
	}
	if (strstr(command_share_host, "long") != NULL) {
		error = each(context, "abcdefghijabcdefghijabcdefghijabcdefghij", "one");
		if (error == 0)
			error = each(context, "ab", "two");
		return error;
	}
	if (strstr(command_share_host, "lock") != NULL)
		return each(context, "Locked", "");
	if (strstr(command_share_host, "many") != NULL || strstr(command_share_host, "more") != NULL) {
		count = strstr(command_share_host, "many") != NULL ? 12 : 257;
		for (index = 1; index <= count; index++) {
			snprintf(name, sizeof(name), "s%02d", index);
			error = each(context, name, "");
			if (error != 0)
				return error;
		}
		return 0;
	}

	error = each(context, "Documents", "Family papers");
	if (error == 0)
		error = each(context, "Photos", "");
	return error;
}

/* A real server's change times do not move between two children. */
static void
steady(
	struct rf_info *info)
{
	info->known &= ~(unsigned)RF_INFO_CHANGED;
}

static int
command_look(
	void *server,
	struct rf_call *call,
	const char *path,
	int follow,
	struct rf_info *info)
{
	int error;

	error = rf_fake_backend.look(server, call, path, follow, info);
	if (error == 0)
		steady(info);
	return error;
}

/* No compositor: the parent runs without notifications and news of the network. */
struct wl_display *wl_display_connect(const char *name) { (void)name; return NULL; }
void wl_display_disconnect(struct wl_display *display) { (void)display; }
int wl_display_get_fd(struct wl_display *display) { (void)display; return -1; }
int wl_display_flush(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch_pending(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch(struct wl_display *display) { (void)display; return 0; }
struct kl_system *kl_system_open(struct wl_display *display) { (void)display; return NULL; }
void kl_system_close(struct kl_system *system) { (void)system; }
int kl_system_dispatch(struct kl_system *system, unsigned *changed) { (void)system; (void)changed; return 0; }
void kl_system_network_get_state(const struct kl_system *system, struct kl_network_state *state) { (void)system; memset(state, 0, sizeof(*state)); }
int kl_system_take_notify_event(struct kl_system *system, struct kl_notify_event *event) { (void)system; (void)event; return 0; }

/* English alone. */
struct kl_settings *kl_settings_open(struct wl_display *display, const char *app) { (void)display; (void)app; return NULL; }
void kl_settings_close(struct kl_settings *settings) { (void)settings; }
int kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback) { (void)settings; (void)key; return fallback; }
const char *kl_tr_language_code(int setting) { (void)setting; return "en"; }
int kl_tr_open(const char *domain, const char *language) { (void)domain; (void)language; return 0; }
const char *kl_tr(const char *english) { return english; }

int
kl_system_notify(
	struct kl_system *system,
	const struct kl_notification *notification,
	uint32_t *request)
{
	(void)system;
	(void)notification;
	(void)request;
	return 0;
}

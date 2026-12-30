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
 * directory of files, there is no compositor, and the number of files a mount
 * has open is read from $HOME/busy.  The kernel is tests/cloud-kernel-fake.c.
 *
 * Hosts:  open...    no question.
 *         secret...  asks for a password; "swordfish" is right, three tries.
 *         newkey...  asks whether to take a new key.
 *         err-WORD   fails to open with the errno of that word (refused,
 *                    password).
 */

#include "userland/desktop/remotefiles/backends.h"
#include "userland/desktop/remotefiles/mount.h"

#include "tests/remote-backend-fake.h"

#include <keiland/keiland_secret.h>
#include <keiland/keiland_system.h>
#include <wayland-client.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define PASSWORD	"swordfish"

static struct rf_backend command_backend;
static char command_hosts[64][64];
static int command_host_count;

static void secret_path(const char *label, char *path);
static int command_open_server(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, void **server);
static int command_password(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, struct rf_question *question);
static void steady(struct rf_info *info);
static int command_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);

/* The protocols of the test: one, the fake server behind questions. */
const struct rf_backend *
rf_backend_find(
	const char *scheme)
{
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

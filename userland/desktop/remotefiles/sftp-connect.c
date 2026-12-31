/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The connection and sign-in of the SFTP backend (sftp-connect.h), on the
 * thread that opens, in this order: the ssh configuration, the keys, the
 * socket, the session's questions (the host key against known_hosts, a
 * password, a passphrase), the server's limits and the top folder.  It reads
 * the same files as ssh(1) does, so that a host is reached the same way.
 *
 * A question to the user is asked without any lock and its time is added to
 * the call's deadline.  A server may end the connection while the user is
 * thinking: then the answer is kept and the connection is made once more,
 * and the kept answer is used for the same question.  Every answer is wiped
 * after use, and no password or passphrase is ever written to a message.
 */

#include "userland/desktop/remotefiles/sftp-connect.h"
#include "userland/desktop/remotefiles/sftp-request.h"
#include "userland/desktop/remotefiles/units.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/ssh/ssh-config.h"
#include "userland/base/ssh/ssh-hostfile.h"
#include "userland/base/ssh/ssh-key.h"

/* The system's configuration, after the user's; a build for a test names another. */
#ifndef RF_SFTP_GLOBAL_CONFIG
#define RF_SFTP_GLOBAL_CONFIG	"/etc/ssh/ssh_config"
#endif

/* The port of SSH. */
#define CONNECT_PORT		22U

/* How long one address has when the configuration says nothing, in milliseconds. */
#define CONNECT_EACH_MS		10000

/* The name that stands for no known_hosts file. */
#define CONNECT_NO_FILE		"/dev/null"

/* The longest path built here. */
#define CONNECT_PATH_MAX	SSH_CONFIG_PATH_MAX

/* The most a read or a write of the best size asks for. */
#define CONNECT_BEST		(2U * 1024U * 1024U)

/* The requests made while connecting. */
enum connect_request {
	CONNECT_REALPATH,
	CONNECT_STAT,
	CONNECT_LIMITS
};

/* What a request of the connection told. */
struct connect_answer {
	char path[SSH_SFTP_PATH_MAX + 1];
	struct ssh_sftp_attrs attrs;
	struct sftp_client_limits limits;
};

/* One request of the connection, freed with the session's requests. */
struct connect_ask {
	struct rf_sftp_ask ask;
	struct sftp_client *client;
	struct connect_answer answer;
};

/*
 * The answer of a question whose connection ended while the user was
 * thinking, kept for the same question of the next connection.
 */
struct connect_kept {
	int held;
	enum rf_ask_kind kind;
	char subject[CONNECT_PATH_MAX];
	char detail[SSH_KEY_FINGERPRINT_SIZE + 16U];
	struct rf_answer answer;
};

/*
 * What one rf_sftp_connect carries through its steps: what was asked, the
 * configuration, where to connect, the key files of the last attempt and the
 * kept answer.  retried says that the connection was made a second time.
 */
struct connect_state {
	const struct rf_target *target;
	const struct rf_asker *asker;
	struct rf_call *call;
	struct ssh_config *config;
	char host[SSH_HOST_MAX + 1];
	char user[SSH_USER_MAX + 1];
	uint16_t port;
	char home[CONNECT_PATH_MAX];
	char key_names[SSH_ENGINE_IDENTITIES_MAX][CONNECT_PATH_MAX];
	int retried;
	struct connect_kept kept;
};

/* The key files of one attempt, wiped once the engine copied them. */
struct connect_keys {
	struct ssh_engine_identity list[SSH_ENGINE_IDENTITIES_MAX];
	uint8_t *bytes[SSH_ENGINE_IDENTITIES_MAX];
	unsigned count;
};

/* The one writer of known_hosts in the process at a time. */
static pthread_mutex_t known_hosts_lock = PTHREAD_MUTEX_INITIALIZER;

static int connect_settings(struct connect_state *state);
static int connect_config_file(struct connect_state *state, const char *path);
static int connect_expand(const struct connect_state *state, const char *path, char *out, size_t size);
static int connect_read_file(const char *path, size_t most, uint8_t **bytes, size_t *size);
static int connect_keys_load(struct connect_state *state, struct connect_keys *keys);
static void connect_keys_free(struct connect_keys *keys);
static int connect_attempt(struct connect_state *state, struct rf_sftp **sftp, int *retry);
static int connect_sign_in(struct connect_state *state, struct rf_sftp *sftp, int *retry);
static int connect_host_key(struct connect_state *state, struct rf_sftp *sftp, const struct rf_sftp_event_told *told, int *retry);
static int connect_password(struct connect_state *state, struct rf_sftp *sftp, const struct rf_sftp_event_told *told, int *retry);
static int connect_passphrase(struct connect_state *state, struct rf_sftp *sftp, const struct rf_sftp_event_told *told, int *retry);
static int connect_ask(struct connect_state *state, struct rf_sftp *sftp, const struct rf_question *question, struct rf_answer *answer, int *retry);
static int connect_known(const struct connect_state *state, const char *path, const uint8_t *public_key, enum ssh_known_result *result);
static unsigned connect_known_line(const struct connect_state *state, const char *path, const uint8_t *public_key, enum ssh_known_result wanted);
static void connect_known_add(const struct connect_state *state, const uint8_t *public_key);
static int connect_known_write(const struct connect_state *state, const char *path, const uint8_t *public_key);
static int connect_place(struct connect_state *state, struct rf_sftp *sftp, struct rf_sftp_place **place);
static int connect_top(struct connect_state *state, struct rf_sftp *sftp, char **top);
static int connect_request(struct rf_sftp *sftp, struct rf_call *call, enum connect_request kind, const char *path, struct connect_answer *answer);
static int connect_reply(struct rf_sftp_ask *base, const struct sftp_client_reply *reply);
static uint32_t connect_size(uint64_t told);
static int64_t connect_now_ms(void);
static void connect_detail(struct rf_call *call, const char *prefix, const char *text);

/*
 * Connects to an SFTP server and finds its top folder.
 */
int
rf_sftp_connect(
	const struct rf_target *target,
	const struct rf_asker *asker,
	struct rf_call *call,
	struct rf_sftp_place **place)
{
	struct connect_state *state;
	struct rf_sftp *sftp;
	int retry;
	int error;

	/* Nothing is connected yet. */
	*place = NULL;

	/* A call that already ended goes no further. */
	error = rf_call_ended(call);
	if (error != 0)
		return error;

	/* What the steps share; it holds answers, so it is wiped at the end. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return ENOMEM;
	state->target = target;
	state->asker = asker;
	state->call = call;

	/* Where to go, from the configuration. */
	sftp = NULL;
	error = connect_settings(state);

	/* Signs in, once more when the server left while the user was asked. */
	if (error == 0) {
		do {
			retry = 0;
			error = connect_attempt(state, &sftp, &retry);
		} while (error == 0 && retry != 0);
	}

	/* Finds the top and what the server can do. */
	if (error == 0) {
		error = connect_place(state, sftp, place);
		if (error != 0)
			rf_sftp_close(sftp);
	}

	/* Lets the configuration and any kept answer go. */
	free(state->config);
	ssh_wipe(state, sizeof(*state));
	free(state);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the place. */
	return 0;
}

/*
 * Ends a connection that has no request under way.
 */
void
rf_sftp_disconnect(
	struct rf_sftp_place *place)
{
	struct rf_file *file;

	/* A place that was never made has nothing to end. */
	if (place == NULL)
		return;

	/* The session says goodbye; then the place goes. */
	rf_sftp_close(place->sftp);

	/*
	 * Frees the files that were never closed: the server's handles ended with
	 * the connection, and no call is under way, so the list needs no lock.
	 */
	while (place->files != NULL) {
		file = place->files;
		place->files = file->next;
		free(file);
	}

	free(place->top);
	free(place);
}

/* Reads the configuration and settles the host, the user and the port. */
static int
connect_settings(
	struct connect_state *state)
{
	const struct rf_target *target;
	struct passwd *account;
	const char *home;
	const char *name;
	size_t length;
	char path[CONNECT_PATH_MAX];
	int error;

	/* The home the user's files are read from. */
	target = state->target;
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0') {
		account = getpwuid(getuid());
		if (account != NULL)
			home = account->pw_dir;
	}
	if (home == NULL || home[0] == '\0' || strlen(home) >= sizeof(state->home)) {
		connect_detail(state->call, "no home folder", "");
		return EINVAL;
	}
	(void)snprintf(state->home, sizeof(state->home), "%s", home);

	/* The configuration is large, so it is not on the stack. */
	state->config = calloc(1, sizeof(*state->config));
	if (state->config == NULL)
		return ENOMEM;
	ssh_config_init(state->config);

	/* The user's file first: the first value given counts. */
	error = connect_expand(state, "~/.ssh/config", path, sizeof(path));
	if (error != 0)
		return error;
	error = connect_config_file(state, path);
	if (error != 0)
		return error;
	error = connect_config_file(state, RF_SFTP_GLOBAL_CONFIG);
	if (error != 0)
		return error;
	ssh_config_defaults(state->config);

	/* A connection through a command is not supported. */
	if (state->config->proxy_command[0] != '\0') {
		connect_detail(state->call, "ProxyCommand is not supported", "");
		return EOPNOTSUPP;
	}

	/* The name connected to. */
	name = target->host;
	if (state->config->host_name[0] != '\0')
		name = state->config->host_name;
	length = strlen(name);
	if (length == 0 || length >= sizeof(state->host)) {
		connect_detail(state->call, "not a host name", "");
		return EINVAL;
	}
	(void)snprintf(state->host, sizeof(state->host), "%s", name);

	/* The user: what was asked for, then the configuration, then the account. */
	name = target->user;
	if (name[0] == '\0')
		name = state->config->user;
	if (name[0] == '\0') {
		account = getpwuid(getuid());
		if (account == NULL) {
			connect_detail(state->call, "no user name", "");
			return EINVAL;
		}
		name = account->pw_name;
	}
	length = strlen(name);
	if (length == 0 || length > SSH_USER_MAX) {
		connect_detail(state->call, "the user name is too long", "");
		return EINVAL;
	}
	(void)snprintf(state->user, sizeof(state->user), "%s", name);

	/* The port: what was asked for, then the configuration, then SSH's. */
	if (target->port > 65535U) {
		connect_detail(state->call, "not a port", "");
		return EINVAL;
	}
	state->port = (uint16_t)target->port;
	if (state->port == 0)
		state->port = state->config->port;
	if (state->port == 0)
		state->port = CONNECT_PORT;

	/* Succeeded: where to go is settled. */
	return 0;
}

/* Applies one configuration file to the host; a file that is not there is passed over. */
static int
connect_config_file(
	struct connect_state *state,
	const char *path)
{
	uint8_t *text;
	size_t size;
	char error_text[SSH_CONFIG_ERROR_MAX];
	char detail[CONNECT_PATH_MAX + SSH_CONFIG_ERROR_MAX];
	int error;

	/* Reads the file; one that is not there says nothing. */
	error = connect_read_file(path, SSH_CONFIG_FILE_MAX, &text, &size);
	if (error == ENOENT || error == ENOTDIR)
		return 0;
	if (error != 0) {
		connect_detail(state->call, path, strerror(error));
		return EINVAL;
	}

	/* A line that cannot be read ends the connection, as for ssh. */
	error_text[0] = '\0';
	error = ssh_config_parse(state->config, (const char *)text, size, state->target->host, error_text);
	free(text);
	if (error != 0) {
		(void)snprintf(detail, sizeof(detail), "%s: %s", path, error_text);
		connect_detail(state->call, detail, "");
		return EINVAL;
	}

	/* Succeeded: the settings of the file are in. */
	return 0;
}

/* Puts the home folder in place of a leading "~"; 0 or ENAMETOOLONG. */
static int
connect_expand(
	const struct connect_state *state,
	const char *path,
	char *out,
	size_t size)
{
	int length;

	/* A path that does not start in the home is taken as it is. */
	if (path[0] != '~' || (path[1] != '/' && path[1] != '\0')) {
		length = snprintf(out, size, "%s", path);
	} else {
		length = snprintf(out, size, "%s%s", state->home, path + 1);
	}
	if (length < 0 || (size_t)length >= size)
		return ENAMETOOLONG;

	/* Succeeded: the path. */
	return 0;
}

/*
 * Reads a whole regular file (or /dev/null) of at most most bytes, with a NUL
 * after it.  0, EFBIG or an errno.
 */
static int
connect_read_file(
	const char *path,
	size_t most,
	uint8_t **bytes,
	size_t *size)
{
	struct stat status;
	uint8_t *read_bytes;
	size_t used;
	ssize_t got;
	int descriptor;
	int compare;
	int error;

	/* Nothing is read yet. */
	*bytes = NULL;
	*size = 0;

	/* A pipe or a device must not stop the connection. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0)
		return errno;
	compare = strcmp(path, CONNECT_NO_FILE);
	error = 0;
	if (fstat(descriptor, &status) != 0) {
		error = errno;
	} else if (compare != 0 && !S_ISREG(status.st_mode)) {
		error = EINVAL;
	}
	if (error != 0) {
		(void)close(descriptor);
		return error;
	}

	/* One byte more than allowed tells a file that is too large. */
	read_bytes = malloc(most + 2U);
	if (read_bytes == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}
	used = 0;
	while (used <= most) {
		got = read(descriptor, read_bytes + used, most + 1U - used);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			error = errno;
			break;
		}
		if (got == 0)
			break;
		used += (size_t)got;
	}
	(void)close(descriptor);
	if (error == 0 && used > most)
		error = EFBIG;
	if (error != 0) {
		ssh_wipe(read_bytes, used);
		free(read_bytes);
		return error;
	}

	/* Succeeded: the bytes are the caller's. */
	read_bytes[used] = 0;
	*bytes = read_bytes;
	*size = used;
	return 0;
}

/* Reads the key files the configuration or the registration names, in their order. */
static int
connect_keys_load(
	struct connect_state *state,
	struct connect_keys *keys)
{
	const char *named;
	char detail[CONNECT_PATH_MAX + 64U];
	char path[CONNECT_PATH_MAX];
	uint8_t *bytes;
	size_t size;
	unsigned index;
	unsigned count;
	int error;

	/* A key file of the registration is the only one, and must be readable. */
	memset(keys, 0, sizeof(*keys));
	count = state->config->identity_count;
	if (state->target->key_file[0] != '\0')
		count = 1;

	/* A file that is not there, or cannot be read, is passed over. */
	for (index = 0; index < count && keys->count < SSH_ENGINE_IDENTITIES_MAX; index++) {
		named = state->config->identity[index];
		if (state->target->key_file[0] != '\0')
			named = state->target->key_file;
		error = connect_expand(state, named, path, sizeof(path));
		bytes = NULL;
		size = 0;
		if (error == 0)
			error = connect_read_file(path, SSH_KEY_FILE_MAX, &bytes, &size);
		if (error != 0 && state->target->key_file[0] != '\0') {
			(void)snprintf(detail, sizeof(detail), "%s: %s", path, strerror(error));
			connect_detail(state->call, "method: ", detail);
			return EPERM;
		}
		if (error != 0)
			continue;

		/* The path names the key for its passphrase. */
		(void)snprintf(state->key_names[keys->count], sizeof(state->key_names[keys->count]), "%s", path);
		keys->bytes[keys->count] = bytes;
		keys->list[keys->count].name = state->key_names[keys->count];
		keys->list[keys->count].file = bytes;
		keys->list[keys->count].size = size;
		keys->count++;
	}

	/* Succeeded: the keys that are there. */
	return 0;
}

/* Wipes and frees the key files. */
static void
connect_keys_free(
	struct connect_keys *keys)
{
	unsigned index;

	/* Each file, secret bytes and all. */
	for (index = 0; index < keys->count; index++) {
		ssh_wipe(keys->bytes[index], keys->list[index].size);
		free(keys->bytes[index]);
		keys->bytes[index] = NULL;
	}
	keys->count = 0;
}

/* Connects and signs in once; *retry asks for another try. */
static int
connect_attempt(
	struct connect_state *state,
	struct rf_sftp **sftp,
	int *retry)
{
	struct connect_keys *keys;
	struct rf_sftp_options options;
	struct rf_sftp *made;
	int64_t each_ms;
	int descriptor;
	int error;

	/* Reads the keys again for each try, as they are wiped after each. */
	*sftp = NULL;
	keys = calloc(1, sizeof(*keys));
	if (keys == NULL)
		return ENOMEM;
	error = connect_keys_load(state, keys);
	if (error != 0) {
		connect_keys_free(keys);
		free(keys);
		return error;
	}

	/* Connects, each address within the configured time. */
	each_ms = CONNECT_EACH_MS;
	if (state->config->connect_timeout != 0)
		each_ms = (int64_t)state->config->connect_timeout * 1000;
	descriptor = -1;
	error = rf_link_dial(state->host, state->port, each_ms, state->call, &descriptor);

	/* Starts the session, which copies the keys. */
	made = NULL;
	if (error == 0) {
		memset(&options, 0, sizeof(options));
		options.user = state->user;
		options.identities = keys->list;
		options.identity_count = keys->count;
		options.pubkey = state->config->pubkey;
		options.password = state->config->password;
		error = rf_sftp_open(descriptor, &options, &made);
	}
	connect_keys_free(keys);
	free(keys);
	if (error != 0)
		return error;

	/* Answers its questions until the server told its version. */
	error = connect_sign_in(state, made, retry);
	if (error != 0 || *retry != 0) {
		rf_sftp_close(made);
		return error;
	}

	/* Succeeded: signed in. */
	*sftp = made;
	return 0;
}

/* Takes the steps of the sign-in until the session is ready. */
static int
connect_sign_in(
	struct connect_state *state,
	struct rf_sftp *sftp,
	int *retry)
{
	struct rf_sftp_event_told told;
	int error;

	/* One question at a time. */
	for (;;) {
		error = rf_sftp_next(sftp, state->call, &told);
		if (error != 0)
			return error;

		/* Acts on what the session waits for. */
		switch (told.event) {
		case RF_SFTP_HOST_KEY:
			error = connect_host_key(state, sftp, &told, retry);
			break;
		case RF_SFTP_PASSWORD:
			error = connect_password(state, sftp, &told, retry);
			break;
		case RF_SFTP_PASSPHRASE:
			error = connect_passphrase(state, sftp, &told, retry);
			break;
		case RF_SFTP_READY:
			return 0;
		default:
			break;
		}
		if (error != 0 || *retry != 0)
			return error;
	}
}

/* Decides about the server's key: known, new (added or asked), changed or revoked. */
static int
connect_host_key(
	struct connect_state *state,
	struct rf_sftp *sftp,
	const struct rf_sftp_event_told *told,
	int *retry)
{
	struct rf_question question;
	struct rf_answer answer;
	enum ssh_known_result user_answer;
	enum ssh_known_result global_answer;
	enum ssh_engine_host_action action;
	uint8_t public_key[SSH_ED25519_PUBLIC];
	char fingerprint[SSH_KEY_FINGERPRINT_SIZE];
	char key_text[SSH_KEY_FINGERPRINT_SIZE + 16U];
	char user_path[CONNECT_PATH_MAX];
	char global_path[CONNECT_PATH_MAX];
	char detail[CONNECT_PATH_MAX + 64U];
	const char *path;
	const char *prefix;
	unsigned line;
	int error;

	/* Only an ed25519 key can be known. */
	error = ssh_key_parse_public_blob(told->key, told->key_size, public_key);
	if (error != 0) {
		(void)rf_sftp_host_answer(sftp, 0);
		connect_detail(state->call, "key-unknown: ", "the server's key is not ed25519");
		return EPERM;
	}
	error = ssh_key_fingerprint(public_key, fingerprint, sizeof(fingerprint));
	if (error != 0)
		return error;

	/* What the user's and the system's known_hosts say. */
	error = connect_expand(state, state->config->user_known_hosts, user_path, sizeof(user_path));
	if (error != 0)
		return error;
	error = connect_expand(state, state->config->global_known_hosts, global_path, sizeof(global_path));
	if (error != 0)
		return error;
	error = connect_known(state, user_path, public_key, &user_answer);
	if (error != 0)
		return error;
	error = connect_known(state, global_path, public_key, &global_answer);
	if (error != 0)
		return error;

	/* The settings decide; whether somebody can answer is the asker's to know. */
	error = ssh_engine_host_decide(user_answer, global_answer, state->config->strict, 0, &action);
	if (error != 0)
		action = SSH_ENGINE_HOST_REFUSE_UNKNOWN;

	switch (action) {
	case SSH_ENGINE_HOST_ACCEPT:
		(void)rf_sftp_host_answer(sftp, 1);
		return 0;
	case SSH_ENGINE_HOST_ADD:
		connect_known_add(state, public_key);
		(void)rf_sftp_host_answer(sftp, 1);
		return 0;
	case SSH_ENGINE_HOST_ASK:
		(void)snprintf(key_text, sizeof(key_text), "ED25519 %s", fingerprint);
		memset(&question, 0, sizeof(question));
		question.kind = RF_ASK_NEW_KEY;
		question.subject = state->host;
		question.detail = key_text;
		error = connect_ask(state, sftp, &question, &answer, retry);
		if (error == 0 && *retry == 0 && answer.yes == 0)
			error = ECANCELED;
		if (error == 0 && *retry == 0) {
			connect_known_add(state, public_key);
			(void)rf_sftp_host_answer(sftp, 1);
		} else if (*retry == 0) {
			(void)rf_sftp_host_answer(sftp, 0);
		}
		ssh_wipe(&answer, sizeof(answer));
		return error;
	default:
		break;
	}

	/* Refused: says which file and line, or that the host is unknown. */
	(void)rf_sftp_host_answer(sftp, 0);
	if (action == SSH_ENGINE_HOST_REFUSE_CHANGED || action == SSH_ENGINE_HOST_REFUSE_REVOKED) {
		prefix = "key-changed: ";
		path = user_path;
		if (action == SSH_ENGINE_HOST_REFUSE_REVOKED) {
			prefix = "key-revoked: ";
			if (user_answer != SSH_KNOWN_REVOKED)
				path = global_path;
			line = connect_known_line(state, path, public_key, SSH_KNOWN_REVOKED);
		} else {
			if (user_answer != SSH_KNOWN_CHANGED)
				path = global_path;
			line = connect_known_line(state, path, public_key, SSH_KNOWN_CHANGED);
		}
		(void)snprintf(detail, sizeof(detail), "%s line %u", path, line);
		connect_detail(state->call, prefix, detail);
		return EPERM;
	}
	connect_detail(state->call, "key-unknown: ", state->host);
	return EPERM;
}

/* Asks the password and gives it to the session. */
static int
connect_password(
	struct connect_state *state,
	struct rf_sftp *sftp,
	const struct rf_sftp_event_told *told,
	int *retry)
{
	struct rf_question question;
	struct rf_answer answer;
	char subject[SSH_USER_MAX + SSH_HOST_MAX + 2U];
	const char *password;
	size_t length;
	int error;

	/* Who and where. */
	(void)snprintf(subject, sizeof(subject), "%s@%s", state->user, state->host);
	memset(&question, 0, sizeof(question));
	question.kind = RF_ASK_PASSWORD;
	question.subject = subject;
	question.detail = "";
	question.again = told->tries != 0;
	question.echo = 0;
	error = connect_ask(state, sftp, &question, &answer, retry);

	/* A password too long for the server's protocol ends the passwords. */
	if (error == 0 && *retry == 0) {
		answer.secret[sizeof(answer.secret) - 1U] = '\0';
		password = answer.secret;
		length = strlen(answer.secret);
		if (length > SSH_PASSWORD_MAX)
			password = NULL;
		(void)rf_sftp_password(sftp, password);
	}

	/* The secret goes at once. */
	ssh_wipe(&answer, sizeof(answer));

	/* Succeeded or not: whether the sign-in goes on. */
	return error;
}

/* Asks the passphrase of a key file and gives it to the session. */
static int
connect_passphrase(
	struct connect_state *state,
	struct rf_sftp *sftp,
	const struct rf_sftp_event_told *told,
	int *retry)
{
	struct rf_question question;
	struct rf_answer answer;
	const char *passphrase;
	size_t length;
	int error;

	/* The key is named by its file. */
	memset(&question, 0, sizeof(question));
	question.kind = RF_ASK_PASSPHRASE;
	question.subject = state->key_names[told->identity % SSH_ENGINE_IDENTITIES_MAX];
	question.detail = "";
	question.again = told->tries != 0;
	question.echo = 0;
	error = connect_ask(state, sftp, &question, &answer, retry);

	/* A wrong one is asked again by the session. */
	if (error == 0 && *retry == 0) {
		answer.secret[sizeof(answer.secret) - 1U] = '\0';
		passphrase = answer.secret;
		length = strlen(answer.secret);
		if (length > SSH_KEY_PASSPHRASE_MAX)
			passphrase = NULL;
		(void)rf_sftp_passphrase(sftp, told->identity, passphrase);
	}

	/* The secret goes at once. */
	ssh_wipe(&answer, sizeof(answer));

	/* Succeeded or not: whether the sign-in goes on. */
	return error;
}

/*
 * Asks the user, or uses the answer kept from a connection the server ended.
 * Returns 0 with the answer (or *retry set), ECANCELED, EAGAIN or why the
 * connection or the call ended.  The caller wipes the answer.
 */
static int
connect_ask(
	struct connect_state *state,
	struct rf_sftp *sftp,
	const struct rf_question *question,
	struct rf_answer *answer,
	int *retry)
{
	struct connect_kept *kept;
	int64_t before_ms;
	int64_t spent_ms;
	int same;
	int result;
	int ended;
	int dead;

	/* The kept answer is for the same question: the same key, file or user. */
	memset(answer, 0, sizeof(*answer));
	kept = &state->kept;
	same = 0;
	if (kept->held != 0 && kept->kind == question->kind && strcmp(kept->subject, question->subject) == 0)
		same = 1;
	if (same != 0 && question->kind == RF_ASK_NEW_KEY && strcmp(kept->detail, question->detail) != 0)
		same = 0;
	if (same != 0) {
		*answer = kept->answer;
		ssh_wipe(kept, sizeof(*kept));
		return 0;
	}

	/* Nobody to ask. */
	if (state->asker == NULL || state->asker->ask == NULL)
		return EAGAIN;

	/* The user may take long, and that time is not the connection's. */
	before_ms = connect_now_ms();
	result = state->asker->ask(state->asker->context, question, answer);
	spent_ms = connect_now_ms() - before_ms;
	if (spent_ms > 0 && state->call->deadline_ms <= INT64_MAX - spent_ms)
		state->call->deadline_ms += spent_ms;

	/* The call may have been given up meanwhile. */
	ended = rf_call_ended(state->call);
	if (ended != 0)
		return ended;
	if (result == EAGAIN)
		return EAGAIN;
	if (result != 0)
		return ECANCELED;

	/* A server that left while the user was thinking is asked again, once. */
	dead = rf_sftp_state(sftp);
	if (dead != 0 && state->retried != 0) {
		connect_detail(state->call, "connection lost", "");
		return dead;
	}
	if (dead != 0) {
		state->retried = 1;
		kept->held = 1;
		kept->kind = question->kind;
		(void)snprintf(kept->subject, sizeof(kept->subject), "%s", question->subject);
		(void)snprintf(kept->detail, sizeof(kept->detail), "%s", question->detail);
		kept->answer = *answer;
		*retry = 1;
	}

	/* Succeeded: the answer, or a new connection to use it on. */
	return 0;
}

/* Looks a key up in one known_hosts file; a file that is not there knows nothing. */
static int
connect_known(
	const struct connect_state *state,
	const char *path,
	const uint8_t *public_key,
	enum ssh_known_result *result)
{
	uint8_t *text;
	size_t size;
	int error;

	/* Reads the file. */
	*result = SSH_KNOWN_ABSENT;
	error = connect_read_file(path, SSH_HOSTFILE_MAX, &text, &size);
	if (error == ENOENT || error == ENOTDIR)
		return 0;
	if (error != 0) {
		connect_detail(state->call, "key-unknown: ", path);
		return EPERM;
	}

	/* A file that cannot be checked might hide a changed key. */
	error = ssh_known_hosts_check((const char *)text, size, state->host, state->port, public_key, result, NULL);
	free(text);
	if (error != 0) {
		connect_detail(state->call, "key-unknown: ", path);
		return EPERM;
	}

	/* Succeeded: what the file says. */
	return 0;
}

/* Finds the number of the first line that says what wanted says; 0 when none. */
static unsigned
connect_known_line(
	const struct connect_state *state,
	const char *path,
	const uint8_t *public_key,
	enum ssh_known_result wanted)
{
	enum ssh_known_result result;
	uint8_t *text;
	const uint8_t *start;
	const uint8_t *end;
	size_t size;
	size_t length;
	size_t offset;
	unsigned line;
	int error;

	/* Reads the file again. */
	error = connect_read_file(path, SSH_HOSTFILE_MAX, &text, &size);
	if (error != 0)
		return 0;

	/* Checks each line by itself. */
	line = 0;
	offset = 0;
	while (offset < size) {
		line++;
		start = text + offset;
		end = memchr(start, '\n', size - offset);
		length = size - offset;
		if (end != NULL)
			length = (size_t)(end - start);
		offset += length + 1U;
		error = ssh_known_hosts_check((const char *)start, length, state->host, state->port, public_key, &result, NULL);
		if (error == 0 && result == wanted) {
			free(text);
			return line;
		}
	}
	free(text);

	/* Not found. */
	return 0;
}

/* Adds the host's key to the user's known_hosts; failing to is not an error. */
static void
connect_known_add(
	const struct connect_state *state,
	const uint8_t *public_key)
{
	char path[CONNECT_PATH_MAX];
	int compare;
	int error;

	/* "no file" keeps nothing. */
	compare = strcmp(state->config->user_known_hosts, CONNECT_NO_FILE);
	if (compare == 0)
		return;

	/* One writer at a time, so that the file's end is seen as it is. */
	error = connect_expand(state, state->config->user_known_hosts, path, sizeof(path));
	if (error == 0) {
		(void)pthread_mutex_lock(&known_hosts_lock);

		error = connect_known_write(state, path, public_key);

		(void)pthread_mutex_unlock(&known_hosts_lock);
	}

	/* The connection goes on without the line; the log does not name the server. */
	if (error != 0)
		fprintf(stderr, "remotefiles: cannot add the server's key to known_hosts: %s\n", strerror(error));
}

/* Appends the line in one write, making the file and ~/.ssh when needed; 0 or an errno. */
static int
connect_known_write(
	const struct connect_state *state,
	const char *path,
	const uint8_t *public_key)
{
	struct ssh_buf line;
	char host[SSH_HOST_MAX + 1];
	char directory[CONNECT_PATH_MAX + sizeof("/.ssh")];
	const char *slash;
	uint8_t *text;
	size_t size;
	size_t index;
	ssize_t written;
	int descriptor;
	int compare;
	int made;
	int ended;
	int error;

	/* OpenSSH writes host names in lower case. */
	for (index = 0; state->host[index] != '\0'; index++) {
		host[index] = state->host[index];
		if (host[index] >= 'A' && host[index] <= 'Z')
			host[index] = (char)(host[index] - 'A' + 'a');
	}
	host[index] = '\0';

	/* Whether the file ends with a whole line. */
	ended = 1;
	error = connect_read_file(path, SSH_HOSTFILE_MAX, &text, &size);
	if (error == 0) {
		if (size != 0 && text[size - 1U] != '\n')
			ended = 0;
		free(text);
	} else if (error != ENOENT) {
		return error;
	}

	/* The line, on a line of its own. */
	ssh_buf_init(&line, SSH_HOSTFILE_LINE_MAX, 0);
	if (ended == 0)
		ssh_buf_put_u8(&line, '\n');
	error = ssh_known_hosts_put_line(host, state->port, public_key, &line);
	if (error != 0) {
		ssh_buf_free(&line);
		return error;
	}

	/* Opens the file, making ~/.ssh for it when that is all that is missing. */
	descriptor = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOCTTY, 0644);
	if (descriptor < 0 && errno == ENOENT) {
		(void)snprintf(directory, sizeof(directory), "%s/.ssh", state->home);
		slash = strrchr(path, '/');
		compare = 1;
		if (slash != NULL && (size_t)(slash - path) == strlen(directory))
			compare = memcmp(path, directory, strlen(directory));
		made = -1;
		if (compare == 0)
			made = mkdir(directory, 0700);

		/* Another process may have made it a moment before. */
		if (made == 0 || (compare == 0 && errno == EEXIST))
			descriptor = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOCTTY, 0644);
		else
			errno = ENOENT;
	}
	if (descriptor < 0) {
		error = errno;
		ssh_buf_free(&line);
		return error;
	}

	/* One write, so that another writer's line is not mixed with it. */
	written = write(descriptor, line.data, line.size);
	error = 0;
	if (written < 0) {
		error = errno;
	} else if ((size_t)written != line.size) {
		error = EIO;
	}
	(void)close(descriptor);
	ssh_buf_free(&line);
	if (error != 0)
		return error;

	/* Succeeded: the key is known. */
	return 0;
}

/* Finds the server's limits, the top folder and what it can do. */
static int
connect_place(
	struct connect_state *state,
	struct rf_sftp *sftp,
	struct rf_sftp_place **place)
{
	struct connect_answer *answer;
	struct rf_sftp_place *made;
	struct rf_link *link;
	unsigned extensions;
	int error;

	/* What the server told in its version. */
	link = rf_sftp_link(sftp);
	rf_link_lock(link);

	extensions = sftp_client_extensions(rf_sftp_client(sftp));

	rf_link_unlock(link);

	/* Allocates the place. */
	made = calloc(1, sizeof(*made));
	answer = calloc(1, sizeof(*answer));
	if (made == NULL || answer == NULL) {
		free(made);
		free(answer);
		return ENOMEM;
	}
	made->sftp = sftp;

	/* The sizes of one request; a server that does not say gets the usual ones. */
	error = 0;
	if ((extensions & SFTP_CLIENT_LIMITS) != 0) {
		error = connect_request(sftp, state->call, CONNECT_LIMITS, "", answer);
		if (error != ENOTCONN && error != ETIMEDOUT && error != ECANCELED) {
			if (error != 0)
				memset(&answer->limits, 0, sizeof(answer->limits));
			error = 0;
		}
	}
	if (error == 0) {
		made->read_size = connect_size(answer->limits.read_max);
		made->write_size = connect_size(answer->limits.write_max);

		/* A WRITE ends at a multiple of RF_PIECE from where it began, so that what a cut one left is told piece by piece. */
		if (made->write_size > RF_PIECE)
			made->write_size -= made->write_size % RF_PIECE;
		error = connect_top(state, sftp, &made->top);
	}
	free(answer);
	if (error != 0) {
		free(made);
		return error;
	}

	/* What the framework may ask of the server. */
	made->abilities.can = RF_CAN_MODE | RF_CAN_TIME | RF_CAN_FOLLOW_LINK;
	if ((extensions & SFTP_CLIENT_POSIX_RENAME) != 0)
		made->abilities.can |= RF_CAN_REPLACE;
	if ((extensions & SFTP_CLIENT_STATVFS) != 0)
		made->abilities.can |= RF_CAN_SPACE;
	if ((extensions & SFTP_CLIENT_FSYNC) != 0)
		made->abilities.can |= RF_CAN_FLUSH;
	made->abilities.time_grain_ns = 1000000000UL;
	made->abilities.read_best = CONNECT_BEST;
	made->abilities.write_best = CONNECT_BEST;
	made->abilities.name_max = 255;
	made->abilities.read_only = 0;

	/* Succeeded: the caller owns the place. */
	*place = made;
	return 0;
}

/* Finds the absolute path of the folder that becomes the top, which must be a folder. */
static int
connect_top(
	struct connect_state *state,
	struct rf_sftp *sftp,
	char **top)
{
	struct connect_answer *answer;
	const char *folder;
	char *joined;
	size_t length;
	int written;
	int error;

	/* The sign-in's folder stands for "" and starts relative folders. */
	*top = NULL;
	folder = state->target->folder;
	answer = calloc(1, sizeof(*answer));
	joined = calloc(1, SSH_SFTP_PATH_MAX + 1U);
	if (answer == NULL || joined == NULL) {
		free(answer);
		free(joined);
		return ENOMEM;
	}
	if (folder[0] == '/') {
		written = snprintf(joined, SSH_SFTP_PATH_MAX + 1U, "%s", folder);
		error = 0;
	} else {
		error = connect_request(sftp, state->call, CONNECT_REALPATH, ".", answer);
		written = 0;
		if (error == 0 && folder[0] != '\0')
			written = snprintf(joined, SSH_SFTP_PATH_MAX + 1U, "%s/%s", answer->path, folder);
		else if (error == 0)
			written = snprintf(joined, SSH_SFTP_PATH_MAX + 1U, "%s", answer->path);
	}
	if (error == 0 && (written < 0 || (size_t)written > SSH_SFTP_PATH_MAX))
		error = ENAMETOOLONG;

	/* The server's own form of the path, then the check that it is a folder. */
	if (error == 0 && folder[0] != '\0')
		error = connect_request(sftp, state->call, CONNECT_REALPATH, joined, answer);
	else if (error == 0)
		(void)snprintf(answer->path, sizeof(answer->path), "%s", joined);
	if (error == 0)
		(void)snprintf(joined, SSH_SFTP_PATH_MAX + 1U, "%s", answer->path);
	if (error == 0)
		error = connect_request(sftp, state->call, CONNECT_STAT, joined, answer);
	if (error == 0 &&
	    (answer->attrs.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0 &&
	    !S_ISDIR((mode_t)answer->attrs.permissions))
		error = ENOTDIR;

	/* "/" and a trailing "/" are written without it. */
	if (error == 0) {
		length = strlen(joined);
		while (length > 0 && joined[length - 1U] == '/') {
			joined[length - 1U] = '\0';
			length--;
		}
		*top = strdup(joined);
		if (*top == NULL)
			error = ENOMEM;
	}
	if (error != 0 && error != ENOMEM)
		connect_detail(state->call, "folder: ", strerror(error));
	free(answer);
	free(joined);
	if (error != 0)
		return error;

	/* Succeeded: the top. */
	return 0;
}

/* Sends one request and waits for its answer. */
static int
connect_request(
	struct rf_sftp *sftp,
	struct rf_call *call,
	enum connect_request kind,
	const char *path,
	struct connect_answer *answer)
{
	struct connect_ask *ask;
	struct rf_sftp_ask *base;
	struct rf_link *link;
	size_t length;
	int error;

	/* The request is queued with the lock held. */
	link = rf_sftp_link(sftp);
	rf_link_lock(link);

	error = rf_sftp_room(sftp, call);
	if (error == 0)
		error = rf_sftp_ask_new(sftp, sizeof(*ask), connect_reply, &base);
	if (error != 0) {
		rf_link_unlock(link);
		return error;
	}
	ask = (struct connect_ask *)base;
	ask->client = rf_sftp_client(sftp);
	length = strlen(path);
	if (kind == CONNECT_REALPATH) {
		error = sftp_client_realpath(ask->client, (const uint8_t *)path, length, &base->id);
	} else if (kind == CONNECT_STAT) {
		error = sftp_client_stat(ask->client, (const uint8_t *)path, length, &base->id);
	} else {
		error = sftp_client_limits(ask->client, &base->id);
	}

	/* The answer is copied out while the lock is still held. */
	if (error == 0) {
		rf_sftp_ask_queued(base);
		error = rf_sftp_ask_wait(base, call);
		if (error == 0)
			*answer = ask->answer;
	}
	rf_sftp_ask_leave(base);

	rf_link_unlock(link);

	/* Succeeded or not: the answer's errno. */
	return error;
}

/* Copies what an answer told into the request, on the link's thread. */
static int
connect_reply(
	struct rf_sftp_ask *base,
	const struct sftp_client_reply *reply)
{
	struct connect_ask *ask;
	const uint8_t *name;
	const uint8_t *long_name;
	size_t name_size;
	size_t long_size;
	struct ssh_sftp_attrs attrs;
	int error;

	/* An answer that could not be read fails this request only. */
	ask = (struct connect_ask *)base;
	if (reply->error != 0)
		return EIO;

	/* What each answer says. */
	switch (reply->type) {
	case SSH_FXP_STATUS:
		if (reply->code == SSH_FX_NO_SUCH_FILE)
			return ENOENT;
		if (reply->code == SSH_FX_PERMISSION_DENIED)
			return EACCES;
		return EIO;
	case SSH_FXP_NAME:
		error = sftp_client_name_next(ask->client, &name, &name_size, &long_name, &long_size, &attrs);
		if (error != 0 || name_size > SSH_SFTP_PATH_MAX)
			return EIO;
		memcpy(ask->answer.path, name, name_size);
		ask->answer.path[name_size] = '\0';
		return 0;
	case SSH_FXP_ATTRS:
		ask->answer.attrs = reply->attrs;
		return 0;
	case SSH_FXP_EXTENDED_REPLY:
		ask->answer.limits = reply->limits;
		return 0;
	default:
		break;
	}

	/* Nothing else answers these requests. */
	return EIO;
}

/* Picks the size of one request from the server's limit. */
static uint32_t
connect_size(
	uint64_t told)
{
	/* 0 means the server did not say. */
	if (told == 0)
		return SFTP_CLIENT_CHUNK;
	if (told > SSH_SFTP_READ_MAX)
		return SSH_SFTP_READ_MAX;

	/* Succeeded: what the server takes. */
	return (uint32_t)told;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
connect_now_ms(
	void)
{
	struct timespec now;
	int64_t now_ms;
	int status;

	/* Reads the clock that never goes back. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Counts in 64 bits. */
	now_ms = (int64_t)now.tv_sec * 1000;
	now_ms += (int64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
}

/* Writes a prefix and a text into the call's detail, never splitting a UTF-8 character. */
static void
connect_detail(
	struct rf_call *call,
	const char *prefix,
	const char *text)
{
	size_t length;
	size_t start;
	uint8_t first;
	size_t needed;
	int written;

	/* Writes what fits. */
	written = snprintf(call->detail, sizeof(call->detail), "%s%s", prefix, text);
	if (written < 0 || (size_t)written < sizeof(call->detail))
		return;

	/* The cut may have split the last character: finds its first byte. */
	length = strlen(call->detail);
	start = length;
	while (start > 0 && ((uint8_t)call->detail[start - 1U] & 0xc0U) == 0x80U)
		start--;
	if (start == 0)
		return;
	first = (uint8_t)call->detail[start - 1U];
	needed = 1;
	if (first >= 0xf0U)
		needed = 4;
	else if (first >= 0xe0U)
		needed = 3;
	else if (first >= 0xc0U)
		needed = 2;

	/* Drops it when not all of it fit. */
	if (length - start + 1U < needed)
		call->detail[start - 1U] = '\0';
}

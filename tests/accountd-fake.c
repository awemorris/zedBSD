/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd-fake: a stand-in for the account daemon, for the tests of programs
 * that use <keiland/keiland_online_account.h> and <keiland/keiland_secret.h>.
 * It speaks the daemon's protocol on a socket of its own, serves any number
 * of clients from one poll loop, keeps everything in memory, and speaks to no
 * service.  Build it with tests/accountd-fake.sh.
 *
 *   accountd-fake -s SOCKET -f FILE [-u STUB_URL]
 *
 *   -s SOCKET    the socket to serve.  Point a program at it with
 *                KL_ACCOUNTD_SOCKET=SOCKET (an absolute path, 100 bytes at
 *                most).  A socket left there by a copy that ended is
 *                replaced.
 *   -f FILE      the accounts and the behaviour, read at start and again on
 *                SIGHUP, after which every client that has asked for a list
 *                gets CHANGED.
 *   -u STUB_URL  the page a sign-in's OPEN names (https://localhost:1/
 *                without it).
 *
 * FILE has one item per line; empty lines and lines starting with '#' are
 * skipped.  An account is eight fields separated by tabs:
 *
 *   ID SERVICE USES STATE ADDRESS NAME TOKEN VALID
 *
 * ID is 32 hexadecimal digits; SERVICE is 1 to 4 (KL_ONLINE_SERVICE_*);
 * USES is the KL_ONLINE_USE_* bits; STATE is KL_ONLINE_OK (0) or
 * KL_ONLINE_SIGN_IN (2); TOKEN is the access token, or for service 4 the
 * password, whose IMAP name is ADDRESS; VALID is the seconds a token is good
 * for.  At most 16 accounts.  The other lines:
 *
 *   services BITS          the services a list says can be added (0x1e)
 *   signin RESULT DETAIL   how a sign-in ends (0, no detail)
 *   secret-errno NUMBER    every request for a named secret ends with this
 *                          number of the protocol (2 ENOSPC, 3 EINVAL, 4 EIO)
 *   fault cut              every request is answered with half a frame and
 *                          the connection closed
 *   fault broken           every request is answered with a frame the
 *                          protocol refuses
 *   fault silent           no request is answered (CANCEL still ends one)
 *
 * What it answers: LIST with the accounts used for the asked uses; TOKEN with
 * the token (a rejected serial that is the current one gives a new token,
 * TOKEN with a number after it); SIGN_IN with OPEN and then the signin line's
 * END; SET_USES and REMOVE change the accounts in memory and send CHANGED;
 * SECRET_SAVE, SECRET_LOAD and SECRET_ERASE keep named secrets (256 at most)
 * in memory, which a reload of FILE leaves alone.
 */

#include "userland/desktop/accountd/protocol.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#define FAKE_CLIENTS		32
#define FAKE_ACCOUNTS		16
#define FAKE_SECRETS		256
#define FAKE_WAITING		64

/* The faults a FILE can ask for. */
#define FAULT_NONE		0
#define FAULT_CUT		1
#define FAULT_BROKEN		2
#define FAULT_SILENT		3

/* One account of the FILE, with its token's serial and renewals. */
struct account {
	char id[ACP_ID_LEN + 1U];
	uint32_t service;
	uint32_t uses;
	uint32_t state;
	char address[ACP_ADDRESS_MAX + 1U];
	char name[ACP_NAME_MAX + 1U];
	char token[ACP_SECRET_MAX + 1U];
	uint32_t valid;
	uint64_t serial;
	unsigned renewed;
};

/* One named secret. */
struct secret {
	char label[ACP_LABEL_MAX + 1U];
	unsigned char bytes[ACP_NAMED_SECRET_MAX];
	size_t size;
};

/* One client: what it has sent of a frame, and the requests left unanswered. */
struct client {
	int descriptor;
	int listed;
	unsigned char input[ACP_FRAME_MAX];
	size_t length;
	uint32_t waiting[FAKE_WAITING];
	size_t waiting_count;
};

/* The accounts and the behaviour, as the last reading of FILE gave them. */
static struct account accounts[FAKE_ACCOUNTS];
static size_t account_count;
static uint32_t services_bits;
static uint32_t signin_result;
static char signin_detail[ACP_DETAIL_MAX + 1U];
static uint32_t secret_errno;
static int fault;

/* The secrets kept, and the clients served. */
static struct secret secrets[FAKE_SECRETS];
static size_t secret_count;
static struct client *clients[FAKE_CLIENTS];

/* The serial the next token is named by. */
static uint64_t next_serial = 1000;

/* The page an OPEN names. */
static const char *stub_url = "https://localhost:1/";

/* The pipe SIGHUP rings. */
static int hup_pipe[2];

static void on_hup(int signal_number);
static void load(const char *path);
static void load_account(char *line);
static int listen_on(const char *path);
static void accept_client(int listener);
static void drop_client(int slot);
static void serve_client(int slot);
static int take_frame(struct client *client, const struct acp_header *header, const unsigned char *body);
static void send_frame(struct client *client, const unsigned char *bytes, size_t length);
static void send_writer(struct client *client, struct acp_writer *writer);
static void send_end(struct client *client, uint32_t request, uint32_t result);
static void send_changed(void);
static void send_secret_end(struct client *client, uint32_t request, uint32_t number);
static void do_list(struct client *client, uint32_t request, uint32_t uses);
static void do_token(struct client *client, uint32_t request, const char *id, uint32_t use, uint64_t rejected);
static void do_sign_in(struct client *client, uint32_t request, const char *id);
static void do_secret(struct client *client, uint16_t op, uint32_t request, const char *label, const unsigned char *bytes, size_t size);
static struct account *find_account(const char *id);

/*
 * Serves the socket until the process is killed.
 */
int
main(
	int argc,
	char **argv)
{
	struct pollfd waited[FAKE_CLIENTS + 2];
	int slot_of[FAKE_CLIENTS + 2];
	struct sigaction action;
	const char *socket_path;
	const char *file_path;
	char byte;
	nfds_t count;
	nfds_t i;
	int listener;
	int option;
	int slot;
	int status;

	/* The options. */
	socket_path = NULL;
	file_path = NULL;
	for (;;) {
		option = getopt(argc, argv, "s:f:u:");
		if (option < 0)
			break;
		switch (option) {
		case 's':
			socket_path = optarg;
			break;
		case 'f':
			file_path = optarg;
			break;
		case 'u':
			stub_url = optarg;
			break;
		default:
			socket_path = NULL;
			break;
		}
	}

	/* Both files are needed. */
	if (socket_path == NULL || file_path == NULL) {
		fprintf(stderr, "usage: accountd-fake -s SOCKET -f FILE [-u STUB_URL]\n");
		return 2;
	}

	/* SIGHUP rings the pipe; a client gone is an error of the write, not a signal. */
	status = pipe(hup_pipe);
	if (status != 0)
		return 1;
	(void)fcntl(hup_pipe[0], F_SETFL, O_NONBLOCK);
	(void)fcntl(hup_pipe[1], F_SETFL, O_NONBLOCK);
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_hup;
	(void)sigaction(SIGHUP, &action, NULL);
	(void)signal(SIGPIPE, SIG_IGN);

	load(file_path);
	listener = listen_on(socket_path);
	if (listener < 0) {
		perror("accountd-fake: listen");
		return 1;
	}

	/* Waits for the pipe, a new client or a client's bytes. */
	for (;;) {
		waited[0].fd = hup_pipe[0];
		waited[0].events = POLLIN;
		waited[1].fd = listener;
		waited[1].events = POLLIN;
		count = 2;
		for (slot = 0; slot < FAKE_CLIENTS; slot++) {
			if (clients[slot] == NULL)
				continue;
			waited[count].fd = clients[slot]->descriptor;
			waited[count].events = POLLIN;
			slot_of[count] = slot;
			count++;
		}

		status = poll(waited, count, -1);
		if (status < 0)
			continue;

		/* A reload, then CHANGED to the clients that listed. */
		if (waited[0].revents != 0) {
			while (read(hup_pipe[0], &byte, 1) > 0)
				;
			load(file_path);
			send_changed();
		}

		/* The clients' bytes, then new clients. */
		for (i = 2; i < count; i++) {
			if (waited[i].revents != 0 && clients[slot_of[i]] != NULL)
				serve_client(slot_of[i]);
		}

		if (waited[1].revents != 0)
			accept_client(listener);
	}

	return 0;
}

/* Rings the pipe for SIGHUP. */
static void
on_hup(
	int signal_number)
{
	const char byte = 1;
	ssize_t written;

	(void)signal_number;
	written = write(hup_pipe[1], &byte, 1);
	(void)written;
}

/* Reads FILE, keeping the serial and the renewals of accounts that stay. */
static void
load(
	const char *path)
{
	static struct account kept[FAKE_ACCOUNTS];
	static char line[ACP_SECRET_MAX + 1024U];
	size_t kept_count;
	size_t i;
	size_t k;
	FILE *file;

	/* What was there, so that a serial does not change by a reload. */
	memcpy(kept, accounts, sizeof(accounts));
	kept_count = account_count;
	account_count = 0;
	services_bits = 0x1eU;
	signin_result = KL_ONLINE_OK;
	signin_detail[0] = '\0';
	secret_errno = 0;
	fault = FAULT_NONE;

	file = fopen(path, "r");
	if (file == NULL) {
		perror("accountd-fake: FILE");
		return;
	}

	/* One item a line. */
	for (;;) {
		if (fgets(line, sizeof(line), file) == NULL)
			break;
		line[strcspn(line, "\n")] = '\0';
		if (line[0] == '\0' || line[0] == '#')
			continue;
		if (strncmp(line, "services ", 9) == 0) {
			services_bits = (uint32_t)strtoul(line + 9, NULL, 0);
		} else if (strncmp(line, "signin ", 7) == 0) {
			char *rest;

			signin_result = (uint32_t)strtoul(line + 7, &rest, 0);
			if (*rest == ' ')
				(void)snprintf(signin_detail, sizeof(signin_detail), "%s", rest + 1);
		} else if (strncmp(line, "secret-errno ", 13) == 0) {
			secret_errno = (uint32_t)strtoul(line + 13, NULL, 0);
		} else if (strcmp(line, "fault cut") == 0) {
			fault = FAULT_CUT;
		} else if (strcmp(line, "fault broken") == 0) {
			fault = FAULT_BROKEN;
		} else if (strcmp(line, "fault silent") == 0) {
			fault = FAULT_SILENT;
		} else {
			load_account(line);
		}
	}

	(void)fclose(file);

	/* The serial and renewals go on. */
	for (i = 0; i < account_count; i++) {
		for (k = 0; k < kept_count; k++) {
			if (strcmp(accounts[i].id, kept[k].id) != 0)
				continue;
			accounts[i].serial = kept[k].serial;
			accounts[i].renewed = kept[k].renewed;
		}
	}
}

/* Reads one account line. */
static void
load_account(
	char *line)
{
	struct account *account;
	char *field[8];
	char *rest;
	int i;

	if (account_count >= FAKE_ACCOUNTS)
		return;

	/* Eight fields separated by tabs. */
	rest = line;
	for (i = 0; i < 8; i++) {
		field[i] = rest;
		if (rest == NULL) {
			fprintf(stderr, "accountd-fake: short account line\n");
			return;
		}

		rest = strchr(rest, '\t');
		if (rest != NULL) {
			*rest = '\0';
			rest++;
		}
	}

	account = &accounts[account_count];
	memset(account, 0, sizeof(*account));
	(void)snprintf(account->id, sizeof(account->id), "%s", field[0]);
	account->service = (uint32_t)strtoul(field[1], NULL, 0);
	account->uses = (uint32_t)strtoul(field[2], NULL, 0);
	account->state = (uint32_t)strtoul(field[3], NULL, 0);
	(void)snprintf(account->address, sizeof(account->address), "%s", field[4]);
	(void)snprintf(account->name, sizeof(account->name), "%s", field[5]);
	(void)snprintf(account->token, sizeof(account->token), "%s", field[6]);
	account->valid = (uint32_t)strtoul(field[7], NULL, 0);
	account->serial = next_serial++;
	account_count++;
}

/* Makes the listening socket, replacing one no copy serves any more. */
static int
listen_on(
	const char *path)
{
	struct sockaddr_un address;
	struct stat status_of_path;
	int descriptor;
	int probe;
	int status;

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	if (strlen(path) >= sizeof(address.sun_path))
		return -1;
	(void)strcpy(address.sun_path, path);

	/* A socket nobody listens on is taken over. */
	status = lstat(path, &status_of_path);
	if (status == 0 && S_ISSOCK(status_of_path.st_mode)) {
		probe = socket(AF_UNIX, SOCK_STREAM, 0);
		if (probe < 0)
			return -1;
		status = connect(probe, (struct sockaddr *)&address, sizeof(address));
		(void)close(probe);
		if (status == 0) {
			errno = EADDRINUSE;
			return -1;
		}

		(void)unlink(path);
	}

	descriptor = socket(AF_UNIX, SOCK_STREAM, 0);
	if (descriptor < 0)
		return -1;
	(void)fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	status = bind(descriptor, (struct sockaddr *)&address, sizeof(address));
	if (status != 0)
		return -1;
	status = listen(descriptor, 64);
	if (status != 0)
		return -1;

	return descriptor;
}

/* Takes a new client. */
static void
accept_client(
	int listener)
{
	int descriptor;
	int slot;

	descriptor = accept(listener, NULL, NULL);
	if (descriptor < 0)
		return;
	(void)fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	for (slot = 0; slot < FAKE_CLIENTS; slot++) {
		if (clients[slot] != NULL)
			continue;
		clients[slot] = calloc(1U, sizeof(*clients[slot]));
		if (clients[slot] == NULL)
			break;
		clients[slot]->descriptor = descriptor;
		return;
	}

	(void)close(descriptor);
}

/* Closes a client. */
static void
drop_client(
	int slot)
{
	(void)close(clients[slot]->descriptor);
	free(clients[slot]);
	clients[slot] = NULL;
}

/* Reads a client and answers each whole frame. */
static void
serve_client(
	int slot)
{
	struct client *client;
	struct acp_header header;
	ssize_t got;
	int status;

	client = clients[slot];
	got = read(client->descriptor, client->input + client->length, sizeof(client->input) - client->length);
	if (got <= 0) {
		drop_client(slot);
		return;
	}

	client->length += (size_t)got;
	for (;;) {
		if (client->length < ACP_HEADER_SIZE)
			return;
		status = acp_header_read(client->input, &header);
		if (status != 0) {
			drop_client(slot);
			return;
		}

		if (client->length < header.length)
			return;
		status = take_frame(client, &header, client->input + ACP_HEADER_SIZE);
		if (status != 0) {
			drop_client(slot);
			return;
		}

		memmove(client->input, client->input + header.length, client->length - header.length);
		client->length -= header.length;
	}
}

/* Answers one request.  Returns -1 when the client is to be closed. */
static int
take_frame(
	struct client *client,
	const struct acp_header *header,
	const unsigned char *body)
{
	unsigned char frame[64];
	struct acp_writer writer;
	struct acp_reader reader;
	struct acp_item item;
	char id[ACP_ID_LEN + 1U];
	char label[ACP_LABEL_MAX + 1U];
	const unsigned char *secret;
	size_t secret_size;
	uint64_t rejected;
	uint32_t use;
	size_t length;
	size_t i;
	int status;

	length = header->length - ACP_HEADER_SIZE;
	status = acp_check(header->op, body, length);
	if (status != 0)
		return -1;

	/* The items the requests carry. */
	id[0] = '\0';
	label[0] = '\0';
	secret = NULL;
	secret_size = 0;
	rejected = 0;
	use = 0;
	acp_read(&reader, body, length);
	for (;;) {
		status = acp_next(&reader, &item);
		if (status <= 0)
			break;
		if (item.tag == ACP_TAG_ID)
			(void)acp_text(&item, id, sizeof(id));
		if (item.tag == ACP_TAG_LABEL)
			(void)acp_text(&item, label, sizeof(label));
		if (item.tag == ACP_TAG_USES)
			(void)acp_u32(&item, &use);
		if (item.tag == ACP_TAG_SERIAL)
			(void)acp_u64(&item, &rejected);
		if (item.tag == ACP_TAG_SECRET) {
			secret = item.data;
			secret_size = item.length;
		}
	}

	/* A CANCEL ends the request left waiting under its number. */
	if (header->op == ACP_OP_CANCEL) {
		for (i = 0; i < client->waiting_count; i++) {
			if (client->waiting[i] != header->request)
				continue;
			client->waiting[i] = client->waiting[--client->waiting_count];
			send_end(client, header->request, KL_ONLINE_CANCELLED);
			break;
		}

		return 0;
	}

	/* The faults. */
	if (fault == FAULT_SILENT) {
		if (client->waiting_count < FAKE_WAITING)
			client->waiting[client->waiting_count++] = header->request;
		return 0;
	}

	if (fault == FAULT_CUT) {
		acp_begin(&writer, frame, sizeof(frame), ACP_OP_END, header->request);
		acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
		(void)acp_end(&writer);
		send_frame(client, frame, 6);
		return -1;
	}

	if (fault == FAULT_BROKEN) {
		acp_begin(&writer, frame, sizeof(frame), ACP_OP_END, header->request);
		length = acp_end(&writer);
		send_frame(client, frame, length);
		return 0;
	}

	switch (header->op) {
	case ACP_OP_LIST:
		client->listed = 1;
		do_list(client, header->request, use);
		break;
	case ACP_OP_TOKEN:
		do_token(client, header->request, id, use, rejected);
		break;
	case ACP_OP_SIGN_IN:
		do_sign_in(client, header->request, id);
		break;
	case ACP_OP_SET_USES:
	case ACP_OP_REMOVE: {
		struct account *account;

		account = find_account(id);
		if (account == NULL) {
			send_end(client, header->request, KL_ONLINE_GONE);
			break;
		}

		if (header->op == ACP_OP_SET_USES) {
			account->uses = use;
		} else {
			memmove(account, account + 1, (size_t)(accounts + account_count - account - 1) * sizeof(*account));
			account_count--;
		}

		send_end(client, header->request, KL_ONLINE_OK);
		send_changed();
		break;
	}
	case ACP_OP_SECRET_SAVE:
	case ACP_OP_SECRET_LOAD:
	case ACP_OP_SECRET_ERASE:
		do_secret(client, header->op, header->request, label, secret, secret_size);
		break;
	default:
		send_end(client, header->request, KL_ONLINE_FAILED);
		break;
	}

	return 0;
}

/* Writes all of the bytes, ignoring a client that has gone. */
static void
send_frame(
	struct client *client,
	const unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t written;

	done = 0;
	while (done < length) {
		written = write(client->descriptor, bytes + done, length - done);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0)
			return;
		done += (size_t)written;
	}
}

/* Finishes a frame, checks it as the protocol says, and sends it. */
static void
send_writer(
	struct client *client,
	struct acp_writer *writer)
{
	struct acp_header header;
	size_t length;
	int status;

	length = acp_end(writer);
	if (length == 0) {
		fprintf(stderr, "accountd-fake: an answer did not fit\n");
		abort();
	}

	status = acp_header_read(writer->bytes, &header);
	if (status == 0)
		status = acp_check(header.op, writer->bytes + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE);
	if (status != 0) {
		fprintf(stderr, "accountd-fake: an answer breaks the protocol\n");
		abort();
	}

	send_frame(client, writer->bytes, length);
}

/* Ends a request with a result. */
static void
send_end(
	struct client *client,
	uint32_t request,
	uint32_t result)
{
	unsigned char frame[64];
	struct acp_writer writer;

	acp_begin(&writer, frame, sizeof(frame), ACP_OP_END, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, result);
	send_writer(client, &writer);
}

/* Sends CHANGED to every client that has listed. */
static void
send_changed(void)
{
	unsigned char frame[ACP_HEADER_SIZE];
	struct acp_writer writer;
	int slot;

	for (slot = 0; slot < FAKE_CLIENTS; slot++) {
		if (clients[slot] == NULL || !clients[slot]->listed)
			continue;
		acp_begin(&writer, frame, sizeof(frame), ACP_OP_CHANGED, 0);
		send_writer(clients[slot], &writer);
	}
}

/* Ends a request for a named secret with the protocol's number. */
static void
send_secret_end(
	struct client *client,
	uint32_t request,
	uint32_t number)
{
	unsigned char frame[64];
	struct acp_writer writer;
	uint32_t result;

	result = KL_ONLINE_OK;
	if (number != ACP_ERR_OK)
		result = KL_ONLINE_FAILED;
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_END, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, result);
	acp_put_u32(&writer, ACP_TAG_ERRNO, number);
	send_writer(client, &writer);
}

/* Answers a list. */
static void
do_list(
	struct client *client,
	uint32_t request,
	uint32_t uses)
{
	static unsigned char frame[ACP_FRAME_MAX];
	const struct account *account;
	struct acp_writer writer;
	uint32_t offered;
	size_t i;

	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_u32(&writer, ACP_TAG_SERVICES, services_bits);
	for (i = 0; i < account_count; i++) {
		account = &accounts[i];
		if (uses != 0 && (account->uses & uses) == 0)
			continue;
		offered = KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR | KL_ONLINE_USE_STORAGE;
		if (account->service == KL_ONLINE_SERVICE_APPLE)
			offered = KL_ONLINE_USE_MAIL | KL_ONLINE_USE_CALENDAR;
		acp_nest(&writer, ACP_TAG_ACCOUNT);
		acp_put_text(&writer, ACP_TAG_ID, account->id);
		acp_put_u32(&writer, ACP_TAG_SERVICE, account->service);
		acp_put_u32(&writer, ACP_TAG_USES, account->uses);
		acp_put_u32(&writer, ACP_TAG_OFFERED, offered);
		acp_put_u32(&writer, ACP_TAG_STATE, account->state);
		acp_put_text(&writer, ACP_TAG_ADDRESS, account->address);
		acp_put_text(&writer, ACP_TAG_NAME, account->name);
		acp_put_u64(&writer, ACP_TAG_USED, 0);
		acp_nest_end(&writer);
	}

	send_writer(client, &writer);
}

/* Answers a token or the password. */
static void
do_token(
	struct client *client,
	uint32_t request,
	const char *id,
	uint32_t use,
	uint64_t rejected)
{
	static unsigned char frame[ACP_FRAME_MAX];
	static char value[ACP_SECRET_MAX + 32U];
	struct account *account;
	struct acp_writer writer;
	uint32_t password;
	uint32_t valid;

	account = find_account(id);
	if (account == NULL) {
		send_end(client, request, KL_ONLINE_GONE);
		return;
	}

	if ((account->uses & use) == 0) {
		send_end(client, request, KL_ONLINE_USE_OFF);
		return;
	}

	if (account->state != KL_ONLINE_OK) {
		send_end(client, request, KL_ONLINE_SIGN_IN);
		return;
	}

	/* A rejected current token is replaced. */
	if (rejected == account->serial) {
		account->renewed++;
		account->serial = next_serial++;
	}

	if (account->renewed == 0) {
		(void)snprintf(value, sizeof(value), "%s", account->token);
	} else {
		(void)snprintf(value, sizeof(value), "%s%u", account->token, account->renewed);
	}

	password = 0;
	valid = account->valid;
	if (account->service == KL_ONLINE_SERVICE_APPLE) {
		password = 1;
		valid = 0;
	}

	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_OK);
	acp_put_bytes(&writer, ACP_TAG_SECRET, value, strlen(value));
	acp_put_u32(&writer, ACP_TAG_PASSWORD, password);
	acp_put_u64(&writer, ACP_TAG_SERIAL, account->serial);
	acp_put_u32(&writer, ACP_TAG_VALID, valid);
	if (password != 0)
		acp_put_text(&writer, ACP_TAG_USER, account->address);
	send_writer(client, &writer);
}

/* Answers a sign-in: the page, then how it ended. */
static void
do_sign_in(
	struct client *client,
	uint32_t request,
	const char *id)
{
	static unsigned char frame[ACP_FRAME_MAX];
	struct acp_writer writer;

	acp_begin(&writer, frame, sizeof(frame), ACP_OP_OPEN, request);
	acp_put_text(&writer, ACP_TAG_URL, stub_url);
	send_writer(client, &writer);

	acp_begin(&writer, frame, sizeof(frame), ACP_OP_END, request);
	acp_put_u32(&writer, ACP_TAG_RESULT, signin_result);
	if (signin_result == KL_ONLINE_OK) {
		if (id[0] == '\0')
			id = "fedcba9876543210fedcba9876543210";
		acp_put_text(&writer, ACP_TAG_ID, id);
	}

	if (signin_detail[0] != '\0')
		acp_put_text(&writer, ACP_TAG_DETAIL, signin_detail);
	send_writer(client, &writer);
}

/* Keeps, gives or erases a named secret. */
static void
do_secret(
	struct client *client,
	uint16_t op,
	uint32_t request,
	const char *label,
	const unsigned char *bytes,
	size_t size)
{
	static unsigned char frame[ACP_FRAME_MAX];
	struct acp_writer writer;
	size_t i;

	if (secret_errno != 0) {
		send_secret_end(client, request, secret_errno);
		return;
	}

	for (i = 0; i < secret_count; i++) {
		if (strcmp(secrets[i].label, label) == 0)
			break;
	}

	if (op == ACP_OP_SECRET_SAVE) {
		if (i == secret_count) {
			if (secret_count >= FAKE_SECRETS) {
				send_secret_end(client, request, ACP_ERR_ENOSPC);
				return;
			}

			secret_count++;
			(void)snprintf(secrets[i].label, sizeof(secrets[i].label), "%s", label);
		}

		memcpy(secrets[i].bytes, bytes, size);
		secrets[i].size = size;
		send_secret_end(client, request, ACP_ERR_OK);
		return;
	}

	if (i == secret_count) {
		send_secret_end(client, request, ACP_ERR_ENOENT);
		return;
	}

	if (op == ACP_OP_SECRET_ERASE) {
		secrets[i] = secrets[--secret_count];
		send_secret_end(client, request, ACP_ERR_OK);
		return;
	}

	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET, request);
	acp_put_u32(&writer, ACP_TAG_ERRNO, ACP_ERR_OK);
	acp_put_bytes(&writer, ACP_TAG_SECRET, secrets[i].bytes, secrets[i].size);
	send_writer(client, &writer);
}

/* Finds an account by its id. */
static struct account *
find_account(
	const char *id)
{
	size_t i;

	for (i = 0; i < account_count; i++) {
		if (strcmp(accounts[i].id, id) == 0)
			return &accounts[i];
	}

	return NULL;
}

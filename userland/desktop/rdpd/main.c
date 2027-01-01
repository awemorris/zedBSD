/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Remote Desktop Protocol server daemon (rdpd) entry point and client loop.
 */

#include "rdpd.h"
#include "userland/desktop/librdp/rdp.h"
#include "userland/desktop/wayland/rdp-headless.h"

#include <arpa/inet.h>
#include <crypto/crypto.h>
#include <crypto/evp.h>
#include <ssl/ssl.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* The error info sent when a user is refused: the server denied the connection (MS-RDPBCGR 2.2.5.1.1). */
#define RDPD_ERRINFO_DENIED	0x00000007U

/* The length of a SHA-256 digest, in bytes. */
#define RDPD_DIGEST_BYTES	32U

/* The longest password --add-user takes, in bytes. */
#define RDPD_PASSWORD_MAX	255U

/* The most connections that have not signed in; one more is closed at once. */
#define RDPD_STARTUPS_MAX	10U

/* The least time from a password to its refusal, in milliseconds. */
#define RDPD_REFUSAL_MS		1000LL

/* How long a connection may take to sign in, in seconds (a test sets its own). */
#ifndef RDPD_LOGIN_GRACE
#define RDPD_LOGIN_GRACE	120U
#endif

/* Marks a parameter a callback's shape gives and this server has no use for. */
#define UNUSED_PARAMETER(name)	((void)(name))

/*
 * One client's connection, served by a child process of its own.
 *
 * It lives on the stack of the client loop for as long as the connection, and
 * the RDP library hands it back to every callback.
 */
struct rdpd_client_ctx {
	int sock;
	/* The write end of this connection's pipe in rdpd_startups; -1 once the client has signed in. */
	int startup_fd;
	SSL *ssl;
	int tls_active;
	int running;
	int authed;
	int is_extend;
	int session_started;
	uint32_t width;
	uint32_t height;
	struct rdp_server *srv;
	struct rdpd_hid hid;
	struct rdpd_session sess;
	uid_t uid;
	gid_t gid;
	char user[64];
	char home[256];
	char shell[128];
	/* The desktop's clipboard text, which the client may ask for (NULL for none). */
	char *clip_text;
	size_t clip_len;
};

/*
 * Set by SIGINT or SIGTERM and never cleared: the accept loop and every client
 * loop end once it is non-zero.
 */
static volatile sig_atomic_t rdpd_stop;

/*
 * The read ends of the pipes of the connections that have not signed in, -1
 * for a free place.
 *
 * The child that serves a connection holds the write end and closes it when
 * its client signs in, and the kernel closes it when the child ends, so a
 * pipe that has hung up gives its place back.  Only the accept loop uses the
 * table; main frees every place before the first connection.
 */
static int rdpd_startups[RDPD_STARTUPS_MAX];

static int startup_take(int *write_end);
static void startup_close_all(void);
static void signed_in(struct rdpd_client_ctx *ctx);
static long long monotonic_ms(void);
static void refusal_wait(long long asked_ms);
static int accept_client(int listen_fd);
static void on_sig(int sig);
static int cb_send_bytes(void *user, const uint8_t *data, size_t len);
static int hex_nibble(char c);
static int ntlm_users_scan(const char *wanted_user, uint8_t out_nt_hash[16]);
static int cb_on_ntlm_lookup(void *user, const char *domain, const char *user_name, uint8_t out_nt_hash[16]);
static void cb_on_auth_request(void *user, const char *domain, const char *user_name, const char *password);
static void cb_on_connected(void *user, uint32_t width, uint32_t height);
static void cb_on_resize(void *user, uint32_t width, uint32_t height);
static void cb_on_input_key(void *user, uint16_t scancode, uint16_t flags);
static void cb_on_input_unicode(void *user, uint16_t codepoint, uint16_t flags);
static void cb_on_input_mouse(void *user, uint16_t flags, uint16_t x, uint16_t y);
static void cb_on_disconnect(void *user, uint32_t error_info);
static void cb_on_clip_offer(void *user, int has_text);
static void cb_on_clip_text(void *user, const char *text, size_t len);
static void cb_on_clip_request(void *user);
static int take_clip_frame(struct rdpd_client_ctx *ctx, uint32_t size);
static void forget_clip(struct rdpd_client_ctx *ctx);
static int read_exact_fd(int fd, uint8_t *buf, size_t len);
static void handle_client(int client_sock, int startup_fd, SSL_CTX *ssl_ctx);
static void ensure_parent_dir(const char *path, mode_t mode);
static int write_file_exact(const char *path, const void *data, size_t len, mode_t mode);
static void save_tls_pem(SSL_CTX *ssl_ctx, const char *cert_path, const char *key_path);
static int valid_ntlm_username(const char *username);
static int cmd_has_user(const char *username);
static int cmd_add_user(const char *username);
static int cmd_fingerprint(int argc, char **argv);

/*
 * Serves Remote Desktop connections on the TCP port, one child process each.
 *
 * "--fingerprint", "--has-user" and "--add-user" do their one job instead and
 * end.  Returns the exit status.
 */
int
main(
	int argc,
	char **argv)
{
	uint16_t port;
	const char *cert_path;
	const char *key_path;
	const SSL_METHOD *method;
	SSL_CTX *ssl_ctx;
	struct sigaction action;
	struct sigaction sa;
	int listen_fd;
	int opt;
	struct sockaddr_in addr;
	int i;
	int m1;
	int m2;
	int m3;
	int c_ok;
	int k_ok;
	int g_ok;
	int b_ok;
	int l_ok;
	int client_fd;
	int startup_fd;
	int asked;
	int status;
	int error;
	unsigned place;
	pid_t pid;
	pid_t wp;

	/* Prints the certificate's fingerprint without starting the server. */
	if (argc >= 2) {
		asked = strcmp(argv[1], "--fingerprint");
		if (asked == 0) {
			status = cmd_fingerprint(argc, argv);

			/* The command's own exit status. */
			return status;
		}
	}

	/* Answers or changes the NTLM users file without starting the server. */
	if (argc >= 3) {
		/* "--has-user" says whether the file has the name. */
		asked = strcmp(argv[1], "--has-user");
		if (asked == 0) {
			status = cmd_has_user(argv[2]);

			/* The command's own exit status. */
			return status;
		}

		/* "--add-user" writes the name's entry. */
		asked = strcmp(argv[1], "--add-user");
		if (asked == 0) {
			status = cmd_add_user(argv[2]);

			/* The command's own exit status. */
			return status;
		}
	}

	/* The system log, which says why a session could not be started. */
	openlog("rdpd", LOG_PID, LOG_DAEMON);

	/* Takes the port and the certificate and key files the options name. */
	port = RDPD_DEFAULT_PORT;
	cert_path = RDPD_CERT_PATH;
	key_path = RDPD_KEY_PATH;
	for (i = 1; i < argc; i++) {
		m1 = strcmp(argv[i], "-p");
		m2 = strcmp(argv[i], "-c");
		m3 = strcmp(argv[i], "-k");

		/* Each option takes the argument after it. */
		if (m1 == 0 && i + 1 < argc) {
			port = (uint16_t)atoi(argv[++i]);
		} else if (m2 == 0 && i + 1 < argc) {
			cert_path = argv[++i];
		} else if (m3 == 0 && i + 1 < argc) {
			key_path = argv[++i];
		}
	}

	/* Installs signal handlers without SA_RESTART so accept returns EINTR. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_sig;
	sigemptyset(&action.sa_mask);
	action.sa_flags = 0;
	(void)sigaction(SIGINT, &action, NULL);
	(void)sigaction(SIGTERM, &action, NULL);

	/* A client that has gone must not end the server, and children are not waited for. */
	signal(SIGPIPE, SIG_IGN);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = SIG_IGN;
	sa.sa_flags = SA_NOCLDWAIT;
	(void)sigaction(SIGCHLD, &sa, NULL);

	/* Makes the TLS context every connection is served with. */
	method = TLS_server_method();
	ssl_ctx = SSL_CTX_new(method);
	if (ssl_ctx == NULL)
		return 1;

	/* Loads the saved certificate and key, or makes and saves a new pair. */
	c_ok = SSL_CTX_use_certificate_file(ssl_ctx, cert_path, SSL_FILETYPE_PEM);
	k_ok = SSL_CTX_use_PrivateKey_file(ssl_ctx, key_path, SSL_FILETYPE_PEM);
	if (c_ok != 1 || k_ok != 1) {
		g_ok = SSL_CTX_generate_self_signed(ssl_ctx, "zedbsd-rdpd");
		if (g_ok != 1) {
			SSL_CTX_free(ssl_ctx);
			return 1;
		}

		/* Keeps the new pair, so the next start shows the same certificate. */
		save_tls_pem(ssl_ctx, cert_path, key_path);
	}

	/* Binds and listens on the configured TCP port. */
	listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	if (listen_fd < 0) {
		SSL_CTX_free(ssl_ctx);
		return 1;
	}

	/* Enables address reuse and binds the listening socket. */
	opt = 1;
	(void)setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons(port);
	b_ok = bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr));
	l_ok = listen(listen_fd, 8);
	if (b_ok != 0 || l_ok != 0) {
		close(listen_fd);
		SSL_CTX_free(ssl_ctx);
		return 1;
	}

	/* No connection is waiting to sign in yet. */
	for (place = 0U; place < RDPD_STARTUPS_MAX; place++)
		rdpd_startups[place] = -1;

	/* Accepts incoming RDP client connections and forks per-session workers. */
	while (!rdpd_stop) {
		/* Reaps any child that has ended. */
		for (;;) {
			wp = waitpid(-1, NULL, WNOHANG);
			if (wp <= 0)
				break;
		}

		/* Accepts the next client connection; a signal only rechecks the stop flag. */
		client_fd = accept_client(listen_fd);
		if (client_fd < 0) {
			if (errno == EINTR)
				continue;

			/* Anything else ends the server. */
			break;
		}

		/* Takes a place among the connections that have not signed in, or lets the client go. */
		error = startup_take(&startup_fd);
		if (error != 0) {
			syslog(LOG_NOTICE, "a connection was closed before sign-in: %s",
			       strerror(error));
			close(client_fd);
			continue;
		}

		/* Forks a worker child for the accepted client. */
		pid = fork();
		if (pid == 0) {
			signal(SIGCHLD, SIG_DFL);
			close(listen_fd);
			startup_close_all();

			/* SIGALRM ends a child whose client does not sign in in time. */
			signal(SIGALRM, SIG_DFL);
			(void)alarm(RDPD_LOGIN_GRACE);
			handle_client(client_fd, startup_fd, ssl_ctx);
			SSL_CTX_free(ssl_ctx);
			_exit(0);
		}

		/* Parent closes its copies; without a child the place is free again. */
		close(startup_fd);
		close(client_fd);
	}

	/* Cleans up listening socket and TLS context on shutdown. */
	close(listen_fd);
	SSL_CTX_free(ssl_ctx);

	/* Succeeded: the server was stopped. */
	return 0;
}

/* Accepts one connection, whose socket the programs a session starts do not get.  Returns -1 with errno when it cannot. */
static int
accept_client(
	int listen_fd)
{
	int client_fd;

	/* Waits for the connection. */
	client_fd = accept(listen_fd, NULL, NULL);
	if (client_fd < 0)
		return -1;

	/* The compositor and what it starts must not hold the connection. */
	(void)fcntl(client_fd, F_SETFD, FD_CLOEXEC);

	/* Succeeded: the caller closes the socket. */
	return client_fd;
}

/*
 * Takes a place in rdpd_startups and gives the write end of its pipe.
 * Returns 0, EAGAIN when no place is free, or the errno value of pipe.
 */
static int
startup_take(
	int *write_end)
{
	struct pollfd waiting;
	unsigned index;
	unsigned place;
	int ends[2];
	int ready;
	int status;

	/* Frees the places of the connections that signed in or ended, and finds a free one. */
	place = RDPD_STARTUPS_MAX;
	for (index = 0U; index < RDPD_STARTUPS_MAX; index++) {
		/* A pipe whose write end is closed has hung up. */
		if (rdpd_startups[index] >= 0) {
			waiting.fd = rdpd_startups[index];
			waiting.events = POLLIN;
			waiting.revents = 0;
			ready = poll(&waiting, 1, 0);
			if (ready > 0) {
				close(rdpd_startups[index]);
				rdpd_startups[index] = -1;
			}
		}

		/* The last free place is taken. */
		if (rdpd_startups[index] < 0)
			place = index;
	}

	/* Every place is a connection that has not signed in. */
	if (place == RDPD_STARTUPS_MAX)
		return EAGAIN;

	/* Makes the pipe that tells when this one has. */
	status = pipe(ends);
	if (status != 0)
		return errno;

	/* The programs a connection starts must not hold the place. */
	(void)fcntl(ends[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(ends[1], F_SETFD, FD_CLOEXEC);

	/* Succeeded: the place is taken until the write end is closed. */
	rdpd_startups[place] = ends[0];
	*write_end = ends[1];
	return 0;
}

/* Closes the accept loop's pipes, which a child has no use for. */
static void
startup_close_all(
	void)
{
	unsigned index;

	/* Closes the read end of every place that is taken. */
	for (index = 0U; index < RDPD_STARTUPS_MAX; index++) {
		if (rdpd_startups[index] >= 0)
			close(rdpd_startups[index]);
		rdpd_startups[index] = -1;
	}
}

/* Notes that the client has signed in: its time limit ends, and its place is free. */
static void
signed_in(
	struct rdpd_client_ctx *ctx)
{
	/* The callbacks let the session start. */
	ctx->authed = 1;

	/* The session lasts as long as the client likes. */
	(void)alarm(0U);

	/* The accept loop sees the pipe hang up. */
	if (ctx->startup_fd >= 0)
		close(ctx->startup_fd);
	ctx->startup_fd = -1;
}

/* Returns the monotonic clock's time in milliseconds. */
static long long
monotonic_ms(
	void)
{
	struct timespec now;

	/* A clock that does not go back. */
	memset(&now, 0, sizeof(now));
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* The time in milliseconds. */
	return (long long)now.tv_sec * 1000LL + (long long)(now.tv_nsec / 1000000L);
}

/* Waits until RDPD_REFUSAL_MS after a password came; the connection keeps its place meanwhile. */
static void
refusal_wait(
	long long asked_ms)
{
	long long now_ms;
	long long left_ms;

	/* A signal only cuts one wait short, unless it stops the server. */
	while (!rdpd_stop) {
		/* How much of the time is left. */
		now_ms = monotonic_ms();
		left_ms = asked_ms + RDPD_REFUSAL_MS - now_ms;
		if (left_ms <= 0)
			break;

		/* Sleeps for the rest. */
		(void)poll(NULL, 0, (int)left_ms);
	}
}

/* Records shutdown signal receipt for the accept/client loops. */
static void
on_sig(
	int sig)
{
	UNUSED_PARAMETER(sig);

	/* Every loop sees this and ends. */
	rdpd_stop = 1;
}

/* Sends outgoing RDP/TLS bytes to the connected client socket. */
static int
cb_send_bytes(
	void *user,
	const uint8_t *data,
	size_t len)
{
	struct rdpd_client_ctx *ctx;
	size_t off;
	ssize_t n;
	int ssl_error;

	/* Takes the connection this output belongs to. */
	ctx = (struct rdpd_client_ctx *)user;

	/* Writes every byte, through TLS once it is up. */
	off = 0U;
	while (off < len) {
		/* TLS carries the bytes after the handshake. */
		if (ctx->tls_active && ctx->ssl != NULL)
			n = SSL_write(ctx->ssl, data + off, (int)(len - off));
		else
			n = send(ctx->sock, data + off, len - off, 0);

		/* A failed write is reported with its reason. */
		if (n <= 0) {
			/* TLS has its own reason beside errno. */
			if (ctx->tls_active && ctx->ssl != NULL) {
				ssl_error = SSL_get_error(ctx->ssl, (int)n);
				fprintf(stderr, "RDPD: SSL_write n=%zd ssl_err=%d errno=%d\n",
					n, ssl_error, errno);
			} else {
				fprintf(stderr, "RDPD: send n=%zd errno=%d\n", n, errno);
			}

			/* The connection cannot be used any further. */
			return -1;
		}

		/* Moves past the bytes that went out. */
		off += (size_t)n;
	}

	/* Succeeded: every byte went out. */
	return 0;
}

/* Decodes one ASCII hexadecimal digit to 0..15, or -1 if invalid. */
static int
hex_nibble(
	char c)
{
	/* The decimal digits. */
	if (c >= '0' && c <= '9')
		return c - '0';

	/* The small letters. */
	if (c >= 'a' && c <= 'f')
		return 10 + (c - 'a');

	/* The capital letters. */
	if (c >= 'A' && c <= 'F')
		return 10 + (c - 'A');

	/* Not a hexadecimal digit. */
	return -1;
}

/* Scans RDPD_NTLM_USERS_PATH for a usable entry (or wanted_user's NT hash). */
static int
ntlm_users_scan(
	const char *wanted_user,
	uint8_t out_nt_hash[16])
{
	FILE *fp;
	char fbuf[4096];
	char line[512];
	char *got;
	size_t len;
	size_t hex_length;
	size_t i;
	char *sep;
	char *val;
	char *extend;
	int order;
	int prefix;
	int hi;
	int lo;
	int ok;
	int found;
	int line_start;
	int at_start;
	int cut;

	/* Opens the NTLM users file using a caller-owned stdio buffer that can be wiped. */
	found = 0;
	fp = fopen(RDPD_NTLM_USERS_PATH, "r");
	if (fp == NULL)
		return 0;

	/* Reads through the buffer of this function. */
	(void)setvbuf(fp, fbuf, _IOFBF, sizeof(fbuf));

	/* Reads user:password or user:ntlm:<hex32> lines until a matching usable entry is found. */
	line_start = 1;
	for (;;) {
		/* The end of the file ends the search. */
		got = fgets(line, (int)sizeof(line), fp);
		if (got == NULL)
			break;

		/* A piece starts a line only when the one before it ended its own. */
		at_start = line_start;
		len = strlen(line);
		line_start = 0;
		if (len > 0U && line[len - 1U] == '\n')
			line_start = 1;

		/* The rest of a line longer than the buffer is no line. */
		if (!at_start)
			continue;

		/* A line that fills the buffer without its ending is cut. */
		cut = 0;
		if (!line_start && len == sizeof(line) - 1U)
			cut = 1;

		/* Drops the line ending. */
		while (len > 0U && (line[len - 1U] == '\n' || line[len - 1U] == '\r'))
			line[--len] = '\0';

		/* Skips empty lines and comments. */
		if (line[0] == '\0' || line[0] == '#')
			continue;

		/* Splits the name from the rest; a line without a name is skipped. */
		sep = strchr(line, ':');
		if (sep == NULL || sep == line)
			continue;

		/* Ends the name where the colon stood. */
		*sep = '\0';
		val = sep + 1;

		/* Skips internal +extend entries when probing for NLA availability. */
		if (wanted_user == NULL) {
			extend = strstr(line, "+extend");
			if (extend != NULL)
				continue;
		} else {
			order = strcmp(line, wanted_user);
			if (order != 0)
				continue;
		}

		/* A cut line is unusable, not a shorter password: the wanted user has no entry, a probe goes on. */
		if (cut && wanted_user != NULL)
			break;
		if (cut)
			continue;

		/* What starts with "ntlm:" is a hash; one that is not 32 hex digits is unusable, not a password. */
		prefix = strncmp(val, "ntlm:", 5U);
		if (prefix == 0) {
			ok = 0;
			hex_length = strlen(val + 5U);
			if (hex_length == 32U)
				ok = 1;

			/* Decodes the 16 bytes, two digits each. */
			for (i = 0U; ok != 0 && i < 16U; i++) {
				hi = hex_nibble(val[5U + i * 2U]);
				lo = hex_nibble(val[5U + i * 2U + 1U]);
				if (hi < 0 || lo < 0) {
					ok = 0;
					break;
				}

				/* The hash is kept only for a caller that asked for it. */
				if (out_nt_hash != NULL)
					out_nt_hash[i] = (uint8_t)((hi << 4) | lo);
			}

			/* A good hash ends the search. */
			if (ok != 0) {
				found = 1;
				break;
			}

			/* The wanted user's one entry is bad; a probe goes on to the next line. */
			if (wanted_user != NULL)
				break;

			/* A probe tries the next line. */
			continue;
		}

		/* Hashes a plaintext password entry when requested. */
		if (out_nt_hash != NULL)
			rdp_ntlm_nt_hash(val, out_nt_hash);

		/* A plaintext password is a usable entry. */
		found = 1;
		break;
	}

	/* Closes the file and erases both the line buffer and stdio buffer before returning. */
	fclose(fp);
	OPENSSL_cleanse(line, sizeof(line));
	OPENSSL_cleanse(fbuf, sizeof(fbuf));

	/* A search that found nothing leaves no part of a hash behind. */
	if (found == 0 && out_nt_hash != NULL)
		OPENSSL_cleanse(out_nt_hash, 16U);

	/* Reports whether a usable entry (or wanted_user) was found. */
	return found;
}

/* Looks up an NTLM NT hash for either an extended display user or an ntlm.users entry. */
static int
cb_on_ntlm_lookup(
	void *user,
	const char *domain,
	const char *user_name,
	uint8_t out_nt_hash[16])
{
	char *extend;
	int error;
	int found;

	UNUSED_PARAMETER(user);
	UNUSED_PARAMETER(domain);

	/* There is no hash for a nameless user. */
	if (user_name == NULL || user_name[0] == '\0')
		return -1;

	/* An extended display's one-time user is known to sessiond. */
	extend = strstr(user_name, "+extend");
	if (extend != NULL) {
		error = rdpd_extend_lookup(user_name, out_nt_hash);
		if (error != 0) {
			fprintf(stderr, "RDPD: extend lookup failed user=%s\n",
				user_name);
			return -1;
		}

		/* Succeeded: sessiond gave the hash. */
		fprintf(stderr, "RDPD: extend lookup ok user=%s\n", user_name);
		return 0;
	}

	/* Every other user must be in the users file. */
	found = ntlm_users_scan(user_name, out_nt_hash);
	if (found == 0)
		return -1;

	/* Succeeded: the file gave the hash. */
	return 0;
}

/* Authenticates client credentials via passkey and accepts or rejects. */
static void
cb_on_auth_request(
	void *user,
	const char *domain,
	const char *user_name,
	const char *password)
{
	struct rdpd_client_ctx *ctx;
	uint8_t expected_hash[16];
	uint8_t got_hash[16];
	uint8_t diff;
	char *extend;
	long long asked_ms;
	size_t i;
	int looked_up;
	int printable;
	int rc;

	UNUSED_PARAMETER(domain);
	ctx = (struct rdpd_client_ctx *)user;

	/* When the password came, which a refusal is timed from. */
	asked_ms = monotonic_ms();

	/* An extended display's one-time user is checked against sessiond's hash. */
	extend = NULL;
	if (user_name != NULL)
		extend = strstr(user_name, "+extend");

	/* An extended display is checked here, not by passkey. */
	if (extend != NULL) {
		diff = 0U;

		/* Asks sessiond for the hash the password must give. */
		looked_up = -1;
		if (password != NULL)
			looked_up = rdpd_extend_lookup(user_name, expected_hash);

		/* Only a password whose user sessiond knows is compared. */
		if (looked_up == 0) {
			rdp_ntlm_nt_hash(password, got_hash);

			/* Compares every byte, so that the time does not tell where they differ. */
			for (i = 0U; i < 16U; i++)
				diff |= (uint8_t)(expected_hash[i] ^ got_hash[i]);

			/* Erases both hashes. */
			OPENSSL_cleanse(expected_hash, sizeof(expected_hash));
			OPENSSL_cleanse(got_hash, sizeof(got_hash));

			/* Lets the extended display in. */
			if (diff == 0U) {
				(void)snprintf(ctx->user, sizeof(ctx->user),
					       "%s", user_name);
				ctx->is_extend = 1;
				signed_in(ctx);
				fprintf(stderr, "RDPD: extend auth ok user=%s\n",
					user_name);
				(void)rdp_server_accept_auth(ctx->srv);
				return;
			}
		}

		/* Refuses the client, not too soon, and ends its loop. */
		fprintf(stderr, "RDPD: extend auth failed user=%s\n", user_name);
		refusal_wait(asked_ms);
		(void)rdp_server_reject_auth(ctx->srv, RDPD_ERRINFO_DENIED);
		ctx->running = 0;
		return;
	}

	/* passkey checks an account's password. */
	rc = rdpd_auth_user(user_name, password, &ctx->uid, &ctx->gid,
			    ctx->home, sizeof(ctx->home),
			    ctx->shell, sizeof(ctx->shell));
	if (rc == 0) {
		(void)snprintf(ctx->user, sizeof(ctx->user), "%s", user_name);
		signed_in(ctx);
		(void)rdp_server_accept_auth(ctx->srv);
	} else {
		/* The client is told little, so the system log says which check refused it. */
		printable = valid_ntlm_username(user_name);
		if (printable) {
			syslog(LOG_NOTICE, "sign-in refused for %s: not the password of the account",
			       user_name);
		} else {
			syslog(LOG_NOTICE, "sign-in refused: not the name of an account");
		}

		/* Refuses the client, not too soon, and ends its loop. */
		refusal_wait(asked_ms);
		(void)rdp_server_reject_auth(ctx->srv, RDPD_ERRINFO_DENIED);
		ctx->running = 0;
	}
}

/* Opens virtual HID and starts the headless Wayland desktop session. */
static void
cb_on_connected(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct rdpd_client_ctx *ctx;
	int attach_rc;
	int rc;

	/* Takes the connection that is now up. */
	ctx = (struct rdpd_client_ctx *)user;

	/* The client's desktop size, 1280x720 where it gave none. */
	ctx->width = 1280U;
	if (width != 0U)
		ctx->width = width;

	/* The height, likewise. */
	ctx->height = 720U;
	if (height != 0U)
		ctx->height = height;

	/* Records the size and whether the user signed in. */
	fprintf(stderr, "RDPD: connected %ux%u authed=%d\n",
		ctx->width, ctx->height, ctx->authed);

	/* A client that has not signed in gets no session. */
	if (!ctx->authed)
		return;

	/* An extended display joins the compositor that is running. */
	if (ctx->is_extend) {
		kwl_rdp_clamp_size(&ctx->width, &ctx->height);
		attach_rc = rdpd_extend_attach(ctx->user, ctx->width,
					       ctx->height, &ctx->sess.rdp_fd);
		fprintf(stderr, "RDPD: extend attach user=%s %ux%u rc=%d fd=%d\n",
			ctx->user, ctx->width, ctx->height, attach_rc,
			ctx->sess.rdp_fd);

		/* Takes the channel the compositor gave, or lets the client go. */
		if (attach_rc == 0) {
			ctx->sess.width = ctx->width;
			ctx->sess.height = ctx->height;
			ctx->session_started = 1;
		} else {
			(void)rdp_server_disconnect(ctx->srv, 0U);
			ctx->running = 0;
		}

		/* The extended display has no session of its own to start. */
		return;
	}

	/* Makes the input device the session reads. */
	rc = rdpd_hid_open(&ctx->hid, ctx->width, ctx->height);
	if (rc != 0) {
		/* Without the input device there is no session either. */
		syslog(LOG_ERR, "no session for %s: cannot open the input device: %s",
		       ctx->user, strerror(rc));
		(void)rdp_server_disconnect(ctx->srv, 0U);
		ctx->running = 0;
		return;
	}

	/* Starts the user's headless desktop. */
	rc = rdpd_session_start(&ctx->sess, ctx->uid, ctx->gid, ctx->user,
				ctx->home, ctx->shell,
				ctx->width, ctx->height, ctx->hid.event_dev);
	if (rc == 0) {
		ctx->session_started = 1;
	} else {
		/* Without a session there is nothing to show: the client is let go. */
		(void)rdp_server_disconnect(ctx->srv, 0U);
		ctx->running = 0;
	}
}

/* Propagates client RDPEDISP resize requests to HID and Wayland. */
static void
cb_on_resize(
	void *user,
	uint32_t width,
	uint32_t height)
{
	struct rdpd_client_ctx *ctx;

	/* Takes the connection the request came on. */
	ctx = (struct rdpd_client_ctx *)user;

	/* Brings the size into the range the compositor takes. */
	kwl_rdp_clamp_size(&width, &height);
	ctx->width = width;
	ctx->height = height;

	/* An extended display has no input device of its own here. */
	if (!ctx->is_extend)
		rdpd_hid_set_size(&ctx->hid, width, height);

	/* Tells the compositor and then the client's graphics. */
	rdpd_session_resize(&ctx->sess, width, height);
	(void)rdp_server_resize(ctx->srv, width, height);
}

/* Forwards client keyboard scancodes into /dev/input/bridge or extended rdp_fd. */
static void
cb_on_input_key(
	void *user,
	uint16_t scancode,
	uint16_t flags)
{
	struct rdpd_client_ctx *ctx;
	uint8_t msg[KWL_RDP_CTRL_HDR_SIZE];

	/* Takes the connection the key came on. */
	ctx = (struct rdpd_client_ctx *)user;

	/* An extended display's keys go to its compositor. */
	if (ctx->is_extend) {
		if (ctx->sess.rdp_fd >= 0) {
			kwl_rdp_pack_ctrl(msg, KWL_RDP_MSG_KEY,
					  (uint32_t)scancode, (uint32_t)flags);
			(void)write(ctx->sess.rdp_fd, msg, sizeof(msg));
		}

		/* The compositor injects the key itself. */
		return;
	}

	/* The session's keys go through its input device. */
	rdpd_hid_key(&ctx->hid, scancode, flags);
}

/* Translates client Fast-Path Unicode events into PS/2 scancode key presses/releases. */
static void
cb_on_input_unicode(
	void *user,
	uint16_t codepoint,
	uint16_t flags)
{
	uint16_t scancode;
	int need_shift;
	int release;
	int error;

	/* A character no key types is dropped. */
	error = rdpd_unicode_to_ps2(codepoint, &scancode, &need_shift);
	if (error != 0)
		return;

	/* Whether the client lets the character go. */
	release = 0;
	if ((flags & RDP_KBD_FLAG_RELEASE) != 0U)
		release = 1;

	/* Presses Shift before the key and lets it go after, as typing does. */
	if (!release) {
		if (need_shift)
			cb_on_input_key(user, 0x2AU, 0U);

		/* Then the key itself. */
		cb_on_input_key(user, scancode, 0U);
	} else {
		cb_on_input_key(user, scancode, RDP_KBD_FLAG_RELEASE);
		if (need_shift)
			cb_on_input_key(user, 0x2AU, RDP_KBD_FLAG_RELEASE);
	}
}

/* Forwards client mouse events into /dev/input/bridge or extended rdp_fd. */
static void
cb_on_input_mouse(
	void *user,
	uint16_t flags,
	uint16_t x,
	uint16_t y)
{
	struct rdpd_client_ctx *ctx;
	uint8_t msg[KWL_RDP_CTRL_HDR_SIZE];
	uint32_t packed_xy;

	/* Takes the connection the pointer came on. */
	ctx = (struct rdpd_client_ctx *)user;

	/* An extended display's pointer goes to its compositor. */
	if (ctx->is_extend) {
		if (ctx->sess.rdp_fd >= 0) {
			packed_xy = ((uint32_t)x << 16) | (uint32_t)y;
			kwl_rdp_pack_ctrl(msg, KWL_RDP_MSG_POINTER,
					  (uint32_t)flags, packed_xy);
			(void)write(ctx->sess.rdp_fd, msg, sizeof(msg));
		}

		/* The compositor injects the pointer itself. */
		return;
	}

	/* The session's pointer goes through its input device. */
	rdpd_hid_mouse(&ctx->hid, flags, x, y);
}

/* Stops the client loop upon RDP disconnect. */
static void
cb_on_disconnect(
	void *user,
	uint32_t error_info)
{
	struct rdpd_client_ctx *ctx;

	UNUSED_PARAMETER(error_info);
	ctx = (struct rdpd_client_ctx *)user;

	/* The client loop ends at its next turn. */
	ctx->running = 0;
}

/* Asks for the text the client says it has copied. */
static void
cb_on_clip_offer(
	void *user,
	int has_text)
{
	struct rdpd_client_ctx *ctx;

	/* Takes the connection that ended. */
	ctx = (struct rdpd_client_ctx *)user;

	/* A copy with no text is not asked for. */
	if (has_text == 0)
		return;

	/* An extended display is another user's desktop, or there is no desktop yet. */
	if (ctx->is_extend || !ctx->session_started)
		return;

	/* Asks the client for the text itself. */
	(void)rdp_server_clip_request(ctx->srv);
}

/* Puts the client's copied text on the desktop's clipboard. */
static void
cb_on_clip_text(
	void *user,
	const char *text,
	size_t len)
{
	struct rdpd_client_ctx *ctx;

	/* Takes the connection the offer came on. */
	ctx = (struct rdpd_client_ctx *)user;

	/* No text, or more than the desktop's clipboard takes, leaves what it has. */
	if (text == NULL || len == 0U || len > KWL_RDP_CLIP_MAX)
		return;

	/* An extended display is another user's desktop, or there is no desktop yet. */
	if (ctx->is_extend || !ctx->session_started)
		return;

	/* The compositor puts it on the clipboard. */
	rdpd_session_clip(&ctx->sess, text, len);
}

/* Answers the client's paste with the desktop's text, or says there is none. */
static void
cb_on_clip_request(
	void *user)
{
	struct rdpd_client_ctx *ctx;

	/* Takes the connection the text came on. */
	ctx = (struct rdpd_client_ctx *)user;

	/* The library answers "none" when no text is held. */
	(void)rdp_server_clip_send(ctx->srv, ctx->clip_text, ctx->clip_len);
}

/* Takes the desktop's clipboard text that a frame header announced, and offers it to the client. */
static int
take_clip_frame(
	struct rdpd_client_ctx *ctx,
	uint32_t size)
{
	char *text;
	int rc;

	/* A length no side sends means the stream is broken. */
	if (size == 0U || size > KWL_RDP_CLIP_MAX)
		return -1;

	/* Reads the text that follows the header. */
	text = malloc(size);
	if (text == NULL)
		return -1;

	/* Takes the whole text out of the stream. */
	rc = read_exact_fd(ctx->sess.rdp_fd, (uint8_t *)text, size);
	if (rc != 0) {
		OPENSSL_cleanse(text, size);
		free(text);
		return -1;
	}

	/* It takes the place of the text before, and the client hears that there is text. */
	forget_clip(ctx);
	ctx->clip_text = text;
	ctx->clip_len = size;
	(void)rdp_server_clip_offer(ctx->srv, 1);

	/* Succeeded: the stream is past the text. */
	return 0;
}

/* Erases and frees the desktop's clipboard text, if any. */
static void
forget_clip(
	struct rdpd_client_ctx *ctx)
{
	/* Nothing is held. */
	if (ctx->clip_text == NULL)
		return;

	/* The text may be a secret the user copied. */
	OPENSSL_cleanse(ctx->clip_text, ctx->clip_len);
	free(ctx->clip_text);
	ctx->clip_text = NULL;
	ctx->clip_len = 0U;
}

/* Reads exactly len bytes from a stream descriptor. */
static int
read_exact_fd(
	int fd,
	uint8_t *buf,
	size_t len)
{
	size_t off;
	ssize_t n;

	/* Reads until the whole length is there. */
	off = 0U;
	while (off < len) {
		/* An interrupted read is tried again. */
		n = read(fd, buf + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;

			/* Any other error ends the stream. */
			return -1;
		}

		/* Checks for EOF before the full message was read. */
		if (n == 0)
			return -1;

		/* Moves past what was read. */
		off += (size_t)n;
	}

	/* Succeeded: the buffer is full. */
	return 0;
}

/* Runs one client RDP session in a dedicated child process. */
static void
handle_client(
	int client_sock,
	int startup_fd,
	SSL_CTX *ssl_ctx)
{
	struct rdpd_client_ctx ctx;
	struct rdp_callbacks cb;
	struct rdp_server_config cfg;
	uint8_t io_buf[16384];
	uint8_t *au_buf;
	size_t au_cap;
	struct pollfd pfds[2];
	nfds_t nfds;
	int nodelay;
	int usable;
	int rc;
	int need_tls;
	int set_ok;
	int acc_ok;
	int ssl_error;
	int pending;
	int n;
	uint8_t hdr[KWL_RDP_FRAME_HDR_SIZE];
	uint32_t flags;
	uint64_t pts_us;
	uint32_t size;
	uint32_t fid;
	uint8_t *nb;
	int conn;
	uint32_t unacked;
	struct rdp_avc_rect rect;
	struct rdp_avc_quant quant;
	struct rdp_avc_stream avc;

	/* Starts the connection's context, with no input device or session yet. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.sock = client_sock;
	ctx.startup_fd = startup_fd;

	/* Small messages such as input echoes are sent at once. */
	nodelay = 1;
	(void)setsockopt(client_sock, IPPROTO_TCP, TCP_NODELAY,
			 &nodelay, sizeof(nodelay));

	/* No input device, compositor channel or sessiond descriptor yet. */
	ctx.hid.fd = -1;
	ctx.sess.rdp_fd = -1;
	ctx.sess.sessiond_fd = -1;
	ctx.running = 1;
	ctx.width = 1280U;
	ctx.height = 720U;

	/* Takes the callbacks the RDP library reports through. */
	memset(&cb, 0, sizeof(cb));
	cb.send_bytes = cb_send_bytes;
	cb.on_auth_request = cb_on_auth_request;

	/* NLA is offered only when the users file has someone to check it with. */
	usable = ntlm_users_scan(NULL, NULL);
	if (usable != 0)
		cb.on_ntlm_lookup = cb_on_ntlm_lookup;

	/* The rest of the callbacks are always taken. */
	cb.on_connected = cb_on_connected;
	cb.on_resize = cb_on_resize;
	cb.on_input_key = cb_on_input_key;
	cb.on_input_unicode = cb_on_input_unicode;
	cb.on_input_mouse = cb_on_input_mouse;
	cb.on_disconnect = cb_on_disconnect;
	cb.on_clip_offer = cb_on_clip_offer;
	cb.on_clip_text = cb_on_clip_text;
	cb.on_clip_request = cb_on_clip_request;

	/* Makes the server side of the protocol, with the certificate it shows. */
	memset(&cfg, 0, sizeof(cfg));
	cfg.width = ctx.width;
	cfg.height = ctx.height;
	cfg.channels = RDP_CHANNEL_CLIPBOARD;
	(void)SSL_CTX_get0_certificate_ASN1(ssl_ctx, &cfg.tls_cert_der,
					    &cfg.tls_cert_der_len);
	ctx.srv = rdp_server_create(&cb, &ctx, &cfg);
	if (ctx.srv == NULL) {
		close(client_sock);
		return;
	}

	/* Allocates initial H.264 Access Unit staging buffer. */
	au_cap = 262144U;
	au_buf = (uint8_t *)malloc(au_cap);
	if (au_buf == NULL) {
		rdp_server_destroy(ctx.srv);
		close(client_sock);
		return;
	}

	/* Multiplexes network RDP traffic and headless Wayland video frames. */
	while (ctx.running && !rdpd_stop) {
		/* Starts TLS once the protocol has asked for it. */
		need_tls = rdp_server_needs_tls(ctx.srv);
		if (need_tls != 0 && !ctx.tls_active) {
			ctx.ssl = SSL_new(ssl_ctx);
			if (ctx.ssl == NULL)
				break;

			/* Does the server's side of the handshake on the socket. */
			set_ok = SSL_set_fd(ctx.ssl, ctx.sock);
			acc_ok = SSL_accept(ctx.ssl);
			if (set_ok != 1 || acc_ok != 1) {
				fprintf(stderr, "RDPD: SSL_accept failed set=%d acc=%d\n",
					set_ok, acc_ok);
				break;
			}

			/* Tells the protocol that the connection is encrypted now. */
			ctx.tls_active = 1;
			rc = rdp_server_tls_established(ctx.srv);
			if (rc != 0)
				break;
		}

		/* Prepares poll descriptors for socket and optional compositor pipe. */
		pfds[0].fd = ctx.sock;
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		nfds = 1U;
		conn = rdp_server_is_gfx_ready(ctx.srv);
		unacked = rdp_server_unacked_frames(ctx.srv);

		/* Frames are read only while the client keeps up with them. */
		if (ctx.session_started && ctx.sess.rdp_fd >= 0) {
			pfds[1].fd = ctx.sess.rdp_fd;
			pfds[1].events = 0;
			if (conn != 0 && unacked < 6U)
				pfds[1].events = POLLIN;

			/* Forgets the events of the turn before. */
			pfds[1].revents = 0;
			nfds = 2U;
		}

		/* Polls both descriptors with a short timeout for signal checks. */
		rc = poll(pfds, nfds, 100);
		if (rc < 0) {
			if (errno == EINTR)
				continue;

			/* Any other failure of poll ends the connection. */
			break;
		}

		/* Reads and feeds incoming RDP/TLS bytes (draining buffered TLS records). */
		if ((pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
			for (;;) {
				/* TLS carries the bytes after the handshake. */
				if (ctx.tls_active)
					n = SSL_read(ctx.ssl, io_buf, sizeof(io_buf));
				else
					n = (int)recv(ctx.sock, io_buf, sizeof(io_buf), 0);

				/* Nothing read is either a wait or the end of the connection. */
				if (n <= 0) {
					if (ctx.tls_active) {
						ssl_error = SSL_get_error(ctx.ssl, n);

						/* TLS only waits for more of a record. */
						if (ssl_error == SSL_ERROR_WANT_READ ||
						    ssl_error == SSL_ERROR_WANT_WRITE)
							break;
						fprintf(stderr, "RDPD: SSL_read n=%d err=%d\n",
							n, ssl_error);
					} else if (errno == EAGAIN || errno == EWOULDBLOCK) {
						break;
					} else {
						fprintf(stderr, "RDPD: recv n=%d errno=%d\n",
							n, errno);
					}

					/* The connection is over. */
					ctx.running = 0;
					break;
				}

				/* Feeds the bytes to the protocol and erases them: they may hold a password. */
				rc = rdp_server_feed(ctx.srv, io_buf, (size_t)n);
				OPENSSL_cleanse(io_buf, (size_t)n);
				if (rc != 0) {
					fprintf(stderr, "RDPD: rdp_server_feed rc=%d\n", rc);

					/* The library has refused a password; the next try waits for this place. */
					if (rc == RDP_ERR_AUTH)
						refusal_wait(monotonic_ms());

					/* The connection is over. */
					ctx.running = 0;
					break;
				}

				/* Goes on only while TLS holds bytes that poll would not report. */
				if (!ctx.tls_active)
					break;

				/* Asks what TLS still holds. */
				pending = SSL_pending(ctx.ssl);
				if (pending <= 0)
					break;
			}

			/* The bytes may have ended the session. */
			if (!ctx.running)
				break;
		}

		/* Detects headless Wayland exit even when frame reading is throttled. */
		if (nfds == 2U && (pfds[1].revents & (POLLHUP | POLLERR)) != 0 &&
		    (pfds[1].revents & POLLIN) == 0) {
			fprintf(stderr, "RDPD: rdp_fd hangup revents=0x%x\n",
				(unsigned)pfds[1].revents);
			break;
		}

		/* Reads encoded H.264 AU from headless Wayland and sends over RDPEGFX. */
		if (nfds == 2U &&
		    (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
			rc = read_exact_fd(ctx.sess.rdp_fd, hdr, sizeof(hdr));
			if (rc != 0) {
				fprintf(stderr, "RDPD: rdp_fd EOF/err rc=%d\n", rc);
				break;
			}

			/* Takes apart the frame header. */
			kwl_rdp_unpack_frame_hdr(hdr, &flags, &pts_us, &size);

			/* A clipboard's text is not a picture. */
			if ((flags & KWL_RDP_FRAME_CLIP) != 0U) {
				rc = take_clip_frame(&ctx, size);
				if (rc != 0)
					break;

				/* Goes on to the next event. */
				continue;
			}

			/* A picture larger than 4 MiB or empty means a broken stream. */
			if (size == 0U || size > 4194304U)
				break;

			/* Grows the staging buffer to the picture. */
			if (size > au_cap) {
				nb = (uint8_t *)realloc(au_buf, size);
				if (nb == NULL)
					break;

				/* Takes the larger buffer in place of the old one. */
				au_buf = nb;
				au_cap = size;
			}

			/* Reads the H.264 Access Unit payload and forwards it to RDPEGFX. */
			rc = read_exact_fd(ctx.sess.rdp_fd, au_buf, size);
			if (rc != 0)
				break;

			/* A client that is not up yet gets no picture. */
			conn = rdp_server_is_connected(ctx.srv);
			if (conn != 0) {
				fid = 0U;

				/* The picture covers the whole desktop. */
				rect.left = 0U;
				rect.top = 0U;
				rect.right = ctx.width;
				rect.bottom = ctx.height;
				quant.qp = 26U;
				quant.quality = 100U;

				/* Sends it as one AVC420 frame stamped in milliseconds. */
				memset(&avc, 0, sizeof(avc));
				avc.luma.rect_count = 1U;
				avc.luma.rects = &rect;
				avc.luma.quants = &quant;
				avc.luma.data = au_buf;
				avc.luma.data_len = size;
				rc = rdp_server_send_avc_frame(
					ctx.srv, RDP_GFX_CODEC_AVC420, &avc,
					(uint32_t)(pts_us / 1000U), &fid);
				if (rc != 0) {
					fprintf(stderr, "RDPD: send_avc fid=%u size=%u rc=%d\n",
						fid, size, rc);
					break;
				}
			}
		}
	}

	/* Releases session, HID, RDP server, TLS, and socket state. */
	OPENSSL_cleanse(io_buf, sizeof(io_buf));
	forget_clip(&ctx);
	free(au_buf);
	rdpd_session_stop(&ctx.sess);
	rdpd_hid_close(&ctx.hid);
	rdp_server_destroy(ctx.srv);

	/* TLS closes with its own message before the socket. */
	if (ctx.ssl != NULL) {
		(void)SSL_shutdown(ctx.ssl);
		SSL_free(ctx.ssl);
	}

	/* Closes the client socket. */
	close(client_sock);
}

/* Ensures the parent directory of path exists (mode 0700). */
static void
ensure_parent_dir(
	const char *path,
	mode_t mode)
{
	char dir[256];
	const char *slash;
	size_t len;

	/* A missing path has no parent. */
	if (path == NULL)
		return;

	/* A path with no directory, or only "/", needs none made. */
	slash = strrchr(path, '/');
	if (slash == NULL || slash == path)
		return;

	/* A directory name too long for the buffer is not made. */
	len = (size_t)(slash - path);
	if (len >= sizeof(dir))
		return;

	/* Makes /var/db and then the directory; either may already be there. */
	memcpy(dir, path, len);
	dir[len] = '\0';
	(void)mkdir(RDPD_STATE_PARENT, 0755);
	(void)mkdir(dir, mode);
}

/* Writes data[0..len) to path with exact mode; unlinks on write failure. */
static int
write_file_exact(
	const char *path,
	const void *data,
	size_t len,
	mode_t mode)
{
	int fd;
	int closed;
	size_t off;
	ssize_t n;
	const uint8_t *p;

	/* Creates the file, and gives it the mode whatever the umask was. */
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
	if (fd < 0)
		return -1;

	/* Sets the exact mode. */
	(void)fchmod(fd, mode);

	/* Writes every byte; a partial file is removed. */
	p = (const uint8_t *)data;
	off = 0U;
	while (off < len) {
		/* An interrupted write is tried again. */
		n = write(fd, p + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;

			/* Any other error leaves no file behind. */
			close(fd);
			(void)unlink(path);
			return -1;
		}

		/* Moves past what was written. */
		off += (size_t)n;
	}

	/* A close that fails means the file may not be on the disk. */
	closed = close(fd);
	if (closed != 0) {
		(void)unlink(path);
		return -1;
	}

	/* Succeeded: the file holds the data. */
	return 0;
}

/* Persists the generated self-signed certificate and private key as PEM. */
static void
save_tls_pem(
	SSL_CTX *ssl_ctx,
	const char *cert_path,
	const char *key_path)
{
	char *cert_pem;
	size_t cert_len;
	char *key_pem;
	size_t key_len;
	volatile char *vp;
	size_t i;
	int exported;
	int error;

	/* Takes the pair as PEM text. */
	cert_pem = NULL;
	cert_len = 0U;
	key_pem = NULL;
	key_len = 0U;
	exported = SSL_CTX_export_PEM(ssl_ctx, &cert_pem, &cert_len,
				      &key_pem, &key_len);
	if (exported != 1) {
		fprintf(stderr, "RDPD: failed to export generated TLS PEM\n");
		return;
	}

	/* Makes the directories the files go in. */
	ensure_parent_dir(cert_path, 0700);
	ensure_parent_dir(key_path, 0700);

	/* Saves the certificate, readable by all. */
	error = write_file_exact(cert_path, cert_pem, cert_len, 0644);
	if (error != 0) {
		fprintf(stderr, "RDPD: failed to save %s: errno=%d\n",
			cert_path, errno);
	}

	/* Saves the key, readable by its owner only. */
	error = write_file_exact(key_path, key_pem, key_len, 0600);
	if (error != 0) {
		fprintf(stderr, "RDPD: failed to save %s: errno=%d\n",
			key_path, errno);
	}

	/* Erases the key text through a volatile pointer, and frees both. */
	vp = (volatile char *)key_pem;
	for (i = 0U; i < key_len; i++)
		vp[i] = '\0';

	/* Frees both PEM strings. */
	free(cert_pem);
	free(key_pem);
}

/* Validates a username for ntlm.users (non-empty, no colon or control chars). */
static int
valid_ntlm_username(
	const char *username)
{
	size_t i;
	unsigned char c;

	/* An empty name is no name. */
	if (username == NULL || username[0] == '\0')
		return 0;

	/* Refuses a colon, a control character and a name past 63 bytes. */
	for (i = 0U; username[i] != '\0'; i++) {
		c = (unsigned char)username[i];
		if (c == ':' || c < 0x20U || c == 0x7fU || i >= 63U)
			return 0;
	}

	/* Succeeded: the name can be written in the file. */
	return 1;
}

/* Checks whether username is present in RDPD_NTLM_USERS_PATH. */
static int
cmd_has_user(
	const char *username)
{
	FILE *fp;
	char line[512];
	char *got;
	size_t ulen;
	size_t len;
	int valid;
	int order;
	int found;
	int line_start;
	int at_start;

	/* A name the file cannot hold is not in it. */
	valid = valid_ntlm_username(username);
	if (!valid)
		return 1;

	/* Opens the users file; without it there is no user. */
	ulen = strlen(username);
	fp = fopen(RDPD_NTLM_USERS_PATH, "r");
	if (fp == NULL)
		return 1;

	/* Looks for a line that starts with the name and a colon. */
	found = 0;
	line_start = 1;
	for (;;) {
		/* The end of the file ends the search. */
		got = fgets(line, sizeof(line), fp);
		if (got == NULL)
			break;

		/* A piece starts a line only when the one before it ended its own. */
		at_start = line_start;
		len = strlen(line);
		line_start = 0;
		if (len > 0U && line[len - 1U] == '\n')
			line_start = 1;

		/* The rest of a line longer than the buffer is no line. */
		if (!at_start)
			continue;

		/* Drops the line ending. */
		while (len > 0U && (line[len - 1U] == '\n' || line[len - 1U] == '\r'))
			line[--len] = '\0';

		/* Skips empty lines and comments. */
		if (line[0] == '\0' || line[0] == '#')
			continue;

		/* Compares the name part of the line. */
		if (len > ulen && line[ulen] == ':') {
			order = strncmp(line, username, ulen);
			if (order == 0) {
				found = 1;
				break;
			}
		}
	}

	/* The line may hold a password. */
	OPENSSL_cleanse(line, sizeof(line));
	fclose(fp);

	/* Exit status 1: the file has no such user. */
	if (!found)
		return 1;

	/* Succeeded: exit status 0, the user is there. */
	return 0;
}

/* Reads password from stdin, hashes it, and atomically updates RDPD_NTLM_USERS_PATH. */
static int
cmd_add_user(
	const char *username)
{
	char password[RDPD_PASSWORD_MAX + 3U];
	uint8_t nt_hash[16];
	char hex[33];
	char tmp_path[256];
	char line[512];
	char entry[128];
	char *got;
	FILE *in_fp;
	FILE *out_fp;
	int out_fd;
	size_t ulen;
	size_t plen;
	size_t len;
	size_t i;
	int valid;
	int order;
	int put;
	int too_long;
	int refused;
	int line_start;
	int left_out;
	int failed;
	int elen;
	int flushed;
	int closed;
	int renamed;
	int write_ok;
	volatile char *vp;
	static const char hex_digits[] = "0123456789abcdef";

	/* Refuses a name the file cannot hold. */
	valid = valid_ntlm_username(username);
	if (!valid)
		return 1;

	/* Reads the password, one line of standard input. */
	got = fgets(password, (int)sizeof(password), stdin);
	if (got == NULL)
		return 1;

	/* A line that did not end in the buffer is too long, whatever it ends with there. */
	plen = strlen(password);
	too_long = 0;
	if (plen == sizeof(password) - 1U && password[plen - 1U] != '\n')
		too_long = 1;

	/* Drops the line ending. */
	while (plen > 0U && (password[plen - 1U] == '\n' || password[plen - 1U] == '\r'))
		password[--plen] = '\0';

	/* An empty line is no password, and the user's old entry stays. */
	if (plen == 0U) {
		fprintf(stderr, "rdpd: the password is empty\n");
		return 1;
	}

	/* A longer password is refused, never cut, and the user's old entry stays. */
	if (too_long || plen > RDPD_PASSWORD_MAX) {
		OPENSSL_cleanse(password, sizeof(password));
		fprintf(stderr, "rdpd: the password is longer than %u bytes\n", RDPD_PASSWORD_MAX);
		return 1;
	}

	/* The entry is saved all the same: the account's password may be set afterwards. */
	refused = rdpd_auth_user(username, password, NULL, NULL, NULL, 0U, NULL, 0U);
	if (refused != 0) {
		fprintf(stderr, "rdpd: warning: this is not the password of the account %s; "
			"sign-in is refused until the two are the same\n", username);
	}

	/* Hashes it and erases the password at once. */
	rdp_ntlm_nt_hash(password, nt_hash);
	vp = (volatile char *)password;
	for (i = 0U; i < sizeof(password); i++)
		vp[i] = '\0';

	/* Writes the hash as 32 hexadecimal digits. */
	for (i = 0U; i < 16U; i++) {
		hex[i * 2U] = hex_digits[(nt_hash[i] >> 4) & 0x0fU];
		hex[i * 2U + 1U] = hex_digits[nt_hash[i] & 0x0fU];
	}

	/* Ends the string. */
	hex[32] = '\0';
	memset(nt_hash, 0, sizeof(nt_hash));

	/* Writes the new file beside the old one, for the owner only. */
	ensure_parent_dir(RDPD_NTLM_USERS_PATH, 0700);
	(void)snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", RDPD_NTLM_USERS_PATH);
	out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (out_fd < 0) {
		memset(hex, 0, sizeof(hex));
		return 1;
	}

	/* Writes through stdio. */
	(void)fchmod(out_fd, 0600);
	out_fp = fdopen(out_fd, "w");
	if (out_fp == NULL) {
		close(out_fd);
		(void)unlink(tmp_path);
		memset(hex, 0, sizeof(hex));
		return 1;
	}

	/* Opens the old file; only one that does not exist has no lines to keep. */
	write_ok = 1;
	ulen = strlen(username);
	in_fp = fopen(RDPD_NTLM_USERS_PATH, "r");
	if (in_fp == NULL && errno != ENOENT) {
		fprintf(stderr, "rdpd: %s: %s\n", RDPD_NTLM_USERS_PATH, strerror(errno));
		write_ok = 0;
	}

	/* Copies every other user's line from the old file. */
	if (in_fp != NULL) {
		line_start = 1;
		left_out = 0;
		for (;;) {
			/* Takes the next line, or the next piece of one that is longer than the buffer. */
			got = fgets(line, sizeof(line), in_fp);
			if (got == NULL)
				break;

			/* A name stands only at the start of a line; the user's old line is left out. */
			len = strlen(line);
			if (line_start) {
				left_out = 0;
				if (len > ulen && line[ulen] == ':') {
					order = strncmp(line, username, ulen);
					if (order == 0)
						left_out = 1;
				}
			}

			/* The next piece starts a line only when this one ended its own. */
			line_start = 0;
			if (len > 0U && line[len - 1U] == '\n')
				line_start = 1;

			/* Every piece of the user's old line goes with it. */
			if (left_out)
				continue;

			/* A line that cannot be written ends the copy. */
			put = fputs(line, out_fp);
			if (put == EOF) {
				write_ok = 0;
				break;
			}
		}

		/* A copy that a read error cut short must not take the place of the old file. */
		failed = ferror(in_fp);
		if (failed != 0) {
			fprintf(stderr, "rdpd: %s: cannot be read to its end\n", RDPD_NTLM_USERS_PATH);
			write_ok = 0;
		}

		/* Ends a last line that had no line ending, so that the new entry starts its own. */
		if (!line_start && !left_out) {
			put = fputc('\n', out_fp);
			if (put == EOF)
				write_ok = 0;
		}

		/* The lines may hold passwords. */
		memset(line, 0, sizeof(line));
		fclose(in_fp);
	}

	/* Makes the user's new entry. */
	elen = snprintf(entry, sizeof(entry), "%s:ntlm:%s\n", username, hex);
	memset(hex, 0, sizeof(hex));

	/* Appends it, if it fitted. */
	if (elen <= 0 || (size_t)elen >= sizeof(entry)) {
		write_ok = 0;
	} else {
		put = fputs(entry, out_fp);
		if (put == EOF)
			write_ok = 0;
	}

	/* The entry holds the hash. */
	memset(entry, 0, sizeof(entry));

	/* Everything must have reached the file. */
	flushed = fflush(out_fp);
	if (flushed != 0)
		write_ok = 0;

	/* Closes the new file; a delayed write error appears here too. */
	closed = fclose(out_fp);
	if (closed != 0)
		write_ok = 0;

	/* Puts the new file in place of the old one only when it is whole. */
	renamed = -1;
	if (write_ok)
		renamed = rename(tmp_path, RDPD_NTLM_USERS_PATH);

	/* A file that was not put in place is removed. */
	if (renamed != 0) {
		(void)unlink(tmp_path);
		return 1;
	}

	/* Succeeded: exit status 0, the entry is saved. */
	return 0;
}

/*
 * Prints the SHA-256 fingerprint of the server's certificate for
 * "rdpd --fingerprint [-c certificate]": one line of 64 small hexadecimal
 * digits, and one in capitals in groups of four as the client's window shows
 * it.  Only the certificate is read, and none is made.  Returns the exit
 * status.
 */
static int
cmd_fingerprint(
	int argc,
	char **argv)
{
	unsigned char digest[RDPD_DIGEST_BYTES];
	const uint8_t *der;
	const char *path;
	const SSL_METHOD *method;
	const EVP_MD *sha256;
	SSL_CTX *context;
	FILE *file;
	size_t der_len;
	size_t byte;
	unsigned int digest_len;
	int option;
	int result;
	int error;
	int index;

	/* The certificate the server serves, unless -c names another. */
	path = RDPD_CERT_PATH;
	for (index = 2; index < argc; index++) {
		/* Only -c is looked at. */
		option = strcmp(argv[index], "-c");
		if (option != 0)
			continue;

		/* -c without a file must not show the default certificate's fingerprint. */
		if (index + 1 >= argc) {
			fprintf(stderr, "usage: rdpd --fingerprint [-c certificate]\n");
			return 1;
		}

		/* Takes the file named after -c. */
		path = argv[++index];
	}

	/* A file that cannot be opened is reported with the system's reason. */
	file = fopen(path, "r");
	if (file == NULL) {
		error = errno;
		fprintf(stderr, "rdpd: %s: %s\n", path, strerror(error));
		return 1;
	}

	/* Only its being there and readable was asked; the library reads it. */
	(void)fclose(file);

	/* A context to load the certificate into, as the server does. */
	method = TLS_server_method();
	context = SSL_CTX_new(method);
	if (context == NULL) {
		fprintf(stderr, "rdpd: %s: cannot set up TLS\n", path);
		return 1;
	}

	/* Loads the certificate from the file. */
	result = SSL_CTX_use_certificate_file(context, path, SSL_FILETYPE_PEM);
	if (result != 1) {
		fprintf(stderr, "rdpd: %s: no PEM certificate can be read from it\n", path);
		SSL_CTX_free(context);
		return 1;
	}

	/* Digests the certificate as it is sent to a client. */
	der = NULL;
	der_len = 0U;
	digest_len = 0U;
	result = SSL_CTX_get0_certificate_ASN1(context, &der, &der_len);
	if (result == 1) {
		sha256 = EVP_sha256();
		result = EVP_Digest(der, der_len, digest, &digest_len, sha256, NULL);
	}

	/* The context is not needed once the digest is taken. */
	SSL_CTX_free(context);
	if (result != 1 || digest_len != RDPD_DIGEST_BYTES) {
		fprintf(stderr, "rdpd: %s: cannot compute the fingerprint\n", path);
		return 1;
	}

	/* The first line: 64 small digits, as the client remembers it. */
	for (byte = 0U; byte < RDPD_DIGEST_BYTES; byte++)
		printf("%02x", digest[byte]);

	/* Ends the first line. */
	printf("\n");

	/* The second line: capitals in groups of four digits, two spaces apart. */
	for (byte = 0U; byte < RDPD_DIGEST_BYTES; byte++) {
		/* Two spaces before each new group. */
		if (byte != 0U && byte % 2U == 0U)
			printf("  ");

		/* The byte's two digits. */
		printf("%02X", digest[byte]);
	}

	/* Ends the second line. */
	printf("\n");

	/* A fingerprint that did not reach the output is a failure. */
	result = fflush(stdout);
	if (result != 0) {
		error = errno;
		fprintf(stderr, "rdpd: cannot write the fingerprint: %s\n", strerror(error));
		return 1;
	}

	/* Succeeded: the fingerprint is written. */
	return 0;
}

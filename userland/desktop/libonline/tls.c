/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Verified TLS 1.2+ client connections and cross-thread cancellation pipes
 * (tls.h), built on libssl and libcrypto.
 *
 * Sockets and cancellation pipes are non-blocking and close-on-exec.  Each
 * address returned by getaddrinfo is tried for up to 10 seconds within the
 * caller's deadline.  Waiting poll calls watch both the socket and the
 * cancellation pipe so cancellation interrupts connecting, handshaking,
 * reading and writing without delay.  SSL_CTX objects are cached per CA file
 * path under a process-wide mutex and recreated whenever the CA file's mtime,
 * size, device or inode changes.
 */

#include "userland/desktop/libonline/tls.h"
#include "userland/desktop/portable.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <crypto/err.h>
#include <crypto/x509.h>
#include <ssl/ssl.h>

/* Default system CA bundle path used when ca_file is NULL. */
#define TLS_DEFAULT_CA_FILE	"/etc/ssl/cert.pem"

/* Maximum number of distinct CA-file SSL_CTX entries cached per process. */
#define TLS_CTX_CACHE_MAX	16U

/* Maximum bytes written per SSL_write call to stay within one TLS record. */
#define TLS_WRITE_CHUNK_MAX	16384U

/*
 * Cross-thread cancellation token backed by a non-blocking pipe.
 *
 * The thread that takes signaled from 0 to 1 writes one byte to write_fd so
 * every poll on read_fd becomes readable immediately and stays readable until
 * the token is reset or freed.  lock keeps a set and a reset from interleaving,
 * which would leave the byte of a token that reads as unset.
 */
struct ol_cancel {
	int read_fd;
	int write_fd;
	int signaled;
	pthread_mutex_t lock;
};

/*
 * One cached TLS client context tied to a specific CA bundle path and its
 * stat snapshot at load time.
 *
 * Protected by tls_ctx_lock; each SSL created from ctx holds its own
 * reference to ctx so replacing or evicting an entry never destroys a
 * context still used by live connections.
 */
struct tls_ctx_entry {
	int in_use;
	char *path;
	SSL_CTX *ctx;
	dev_t dev;
	ino_t ino;
	off_t size;
	int64_t mtime_sec;
	int64_t mtime_nsec;
	uint64_t last_used;
};

/*
 * An established, verified TLS 1.2+ client session over a non-blocking TCP
 * socket.
 *
 * Owned by one thread at a time; cancel is borrowed from the active caller
 * and may be replaced via ol_tls_set_cancel before returning the connection
 * to a pool.  failed and eof_seen prevent an unhealthy connection from
 * reporting itself idle.
 */
struct ol_tls {
	int descriptor;
	SSL *ssl;
	struct ol_cancel *cancel;
	int failed;
	int eof_seen;
};

/*
 * Process-wide cache of verified TLS client contexts keyed by CA file path.
 *
 * tls_ctx_lock protects tls_ctx_cache and tls_ctx_clock, and is held across
 * SSL_new so a cached SSL_CTX cannot lose its cache reference concurrently.
 */
static pthread_mutex_t tls_ctx_lock = PTHREAD_MUTEX_INITIALIZER;
static struct tls_ctx_entry tls_ctx_cache[TLS_CTX_CACHE_MAX];
static uint64_t tls_ctx_clock;

static int tls_set_fd_flags(int descriptor);
static int tls_remaining_ms(int64_t deadline);
static int tls_wait_socket(int descriptor, short events, int64_t deadline, struct ol_cancel *cancel);
static int tls_host_has_controls(const char *text);
static int tls_host_is_ip(const char *host);
static int tls_stat_matches(const struct tls_ctx_entry *entry, const struct stat *info);
static int tls_build_ctx(const char *path, SSL_CTX **out_ctx);
static int tls_acquire_ssl(const char *ca_file, SSL **out_ssl);
static int tls_connect_one(const struct addrinfo *address, int64_t deadline, struct ol_cancel *cancel, int *out_fd);
static int tls_connect_host(const char *host, unsigned port, int64_t total_deadline, struct ol_cancel *cancel, int *out_fd);
static int tls_handshake(int descriptor, const char *host, const char *ca_file, int64_t deadline, struct ol_cancel *cancel, SSL **out_ssl);

/*
 * Creates a new unset cancellation token backed by a non-blocking pipe.
 *
 * Returns 0 with *cancel populated, or an errno value on failure.
 */
int
ol_cancel_new(
	struct ol_cancel **cancel)
{
	struct ol_cancel *token;
	int descriptors[2];
	int status;
	int error;

	/* Refuses a missing output pointer. */
	if (cancel == NULL)
		return EINVAL;
	*cancel = NULL;

	/* Allocates the cancellation token. */
	token = calloc(1U, sizeof(*token));
	if (token == NULL)
		return ENOMEM;
	token->read_fd = -1;
	token->write_fd = -1;

	/* Creates the wake pipe. */
	status = pipe(descriptors);
	if (status != 0) {
		error = errno;
		free(token);
		return error;
	}

	/* Marks both ends non-blocking and close-on-exec. */
	error = tls_set_fd_flags(descriptors[0]);
	if (error != 0) {
		(void)close(descriptors[0]);
		(void)close(descriptors[1]);
		free(token);
		return error;
	}
	error = tls_set_fd_flags(descriptors[1]);
	if (error != 0) {
		(void)close(descriptors[0]);
		(void)close(descriptors[1]);
		free(token);
		return error;
	}

	/* Makes the lock of sets and resets. */
	error = pthread_mutex_init(&token->lock, NULL);
	if (error != 0) {
		(void)close(descriptors[0]);
		(void)close(descriptors[1]);
		free(token);
		return error;
	}

	/* Publishes the initialized cancellation token. */
	token->read_fd = descriptors[0];
	token->write_fd = descriptors[1];
	token->signaled = 0;
	*cancel = token;

	/* Succeeded: caller owns the cancellation token. */
	return 0;
}

/*
 * Signals cancellation from any thread and wakes any waiting poll calls.
 *
 * Safe to call repeatedly or with NULL; only the first call writes to the pipe.
 */
void
ol_cancel_set(
	struct ol_cancel *cancel)
{
	unsigned char wake;
	ssize_t written;
	int previous;

	/* Ignores a missing token. */
	if (cancel == NULL)
		return;

	(void)pthread_mutex_lock(&cancel->lock);

	/*
	 * Transitions signaled from 0 to 1 atomically so only one caller
	 * writes the wake byte to the pipe.
	 */
	previous = portable_atomic_exchange(&cancel->signaled, 1, PORTABLE_ACQ_REL);
	if (previous != 0) {
		(void)pthread_mutex_unlock(&cancel->lock);
		return;
	}

	/* Writes one byte so every poll watching read_fd wakes immediately. */
	wake = 1U;
	for (;;) {
		written = write(cancel->write_fd, &wake, 1U);
		if (written >= 0)
			break;
		if (errno != EINTR)
			break;
	}

	(void)pthread_mutex_unlock(&cancel->lock);
}

/*
 * Makes a signaled token unset again, so that the same token serves calls made
 * from now on.  A call that saw it signaled stays cancelled; safe with NULL.
 */
void
ol_cancel_reset(
	struct ol_cancel *cancel)
{
	unsigned char bytes[16];
	ssize_t got;

	/* Ignores a missing token. */
	if (cancel == NULL)
		return;

	(void)pthread_mutex_lock(&cancel->lock);

	/* Empties the pipe, so that a poll on it waits again. */
	for (;;) {
		got = read(cancel->read_fd, bytes, sizeof(bytes));
		if (got > 0)
			continue;
		if (got < 0 && errno == EINTR)
			continue;
		break;
	}
	portable_atomic_store(&cancel->signaled, 0, PORTABLE_RELEASE);

	(void)pthread_mutex_unlock(&cancel->lock);
}

/*
 * Reports whether cancel has been signaled (1) or not (0).
 *
 * Returns 0 when cancel is NULL.
 */
int
ol_cancel_is_set(
	const struct ol_cancel *cancel)
{
	int value;

	/* A NULL token is never canceled. */
	if (cancel == NULL)
		return 0;

	/* Reads the atomic cancellation flag with acquire ordering. */
	value = portable_atomic_load(&cancel->signaled, PORTABLE_ACQUIRE);
	if (value != 0)
		return 1;

	/* Succeeded: cancellation has not been requested. */
	return 0;
}

/*
 * Closes the cancellation pipe and frees cancel; safe with NULL.
 */
void
ol_cancel_free(
	struct ol_cancel *cancel)
{
	/* Ignores a missing token. */
	if (cancel == NULL)
		return;

	/* Closes both pipe descriptors before releasing storage. */
	if (cancel->read_fd >= 0)
		(void)close(cancel->read_fd);
	if (cancel->write_fd >= 0)
		(void)close(cancel->write_fd);
	(void)pthread_mutex_destroy(&cancel->lock);
	free(cancel);
}

/*
 * Returns the current monotonic clock timestamp in milliseconds.
 */
int64_t
ol_clock_ms(
	void)
{
	struct timespec now;
	int status;

	/* Falls back to zero if the clock cannot be read so deadlines expire immediately. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Succeeded: monotonic timestamp in milliseconds. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/*
 * Resolves host, connects TCP across resolved addresses (up to 10 seconds
 * each within deadline) and completes a verified TLS 1.2+ handshake.
 *
 * Returns 0 with *tls populated, ECANCELED if cancel fires, ETIMEDOUT on
 * deadline expiry, or an errno value on resolution, socket or TLS failure.
 */
int
ol_tls_connect(
	const char *host,
	unsigned port,
	const char *ca_file,
	int64_t deadline,
	struct ol_cancel *cancel,
	struct ol_tls **tls)
{
	struct ol_tls *session;
	int bad_host;
	int canceled;
	int error;

	/* Refuses invalid endpoint parameters or a missing output pointer. */
	if (host == NULL || host[0] == '\0' || port == 0U || port > 65535U || tls == NULL)
		return EINVAL;
	*tls = NULL;

	/* Rejects host names containing control characters or spaces. */
	bad_host = tls_host_has_controls(host);
	if (bad_host != 0)
		return EINVAL;

	/* Stops immediately when cancellation is already set. */
	canceled = ol_cancel_is_set(cancel);
	if (canceled != 0)
		return ECANCELED;

	/* Allocates the TLS connection handle. */
	session = calloc(1U, sizeof(*session));
	if (session == NULL)
		return ENOMEM;
	session->descriptor = -1;
	session->cancel = cancel;

	/* Connects TCP to the first reachable resolved address within deadline. */
	error = tls_connect_host(host, port, deadline, cancel, &session->descriptor);
	if (error != 0) {
		free(session);
		return error;
	}

	/* Completes the strictly verified TLS 1.2+ handshake. */
	error = tls_handshake(session->descriptor, host, ca_file, deadline, cancel, &session->ssl);
	if (error != 0) {
		(void)close(session->descriptor);
		free(session);
		return error;
	}

	/* Succeeded: verified TLS connection is ready for I/O. */
	*tls = session;
	return 0;
}

/*
 * Replaces the borrowed cancellation token watched by subsequent I/O on tls.
 *
 * Callers pooling a connection clear it to NULL between requests so a
 * per-request token is never dereferenced after it is freed.
 */
void
ol_tls_set_cancel(
	struct ol_tls *tls,
	struct ol_cancel *cancel)
{
	/* Ignores a missing handle. */
	if (tls == NULL)
		return;

	/* Updates the active cancellation handle. */
	tls->cancel = cancel;
}

/*
 * Writes all length bytes over a connected TLS session before deadline.
 *
 * Returns 0 on success, ECANCELED on cancellation, ETIMEDOUT on deadline
 * expiry, or ECONNRESET on transport failure.
 */
int
ol_tls_write(
	struct ol_tls *tls,
	const void *bytes,
	size_t length,
	int64_t deadline)
{
	const unsigned char *cursor;
	size_t done;
	int chunk;
	int result;
	int reason;
	int canceled;
	int error;

	/* Refuses invalid arguments. */
	if (tls == NULL || tls->ssl == NULL || (bytes == NULL && length != 0U))
		return EINVAL;

	/* Stops immediately when cancellation is already set. */
	canceled = ol_cancel_is_set(tls->cancel);
	if (canceled != 0) {
		tls->failed = 1;
		return ECANCELED;
	}

	/* Sends chunks of up to 16 KiB, keeping arguments unchanged across WANT_* retries. */
	cursor = (const unsigned char *)bytes;
	done = 0U;
	while (done < length) {
		chunk = (int)TLS_WRITE_CHUNK_MAX;
		if (length - done < (size_t)chunk)
			chunk = (int)(length - done);
		for (;;) {
			canceled = ol_cancel_is_set(tls->cancel);
			if (canceled != 0) {
				tls->failed = 1;
				return ECANCELED;
			}
			ERR_clear_error();
			result = SSL_write(tls->ssl, cursor + done, chunk);
			if (result > 0) {
				done += (size_t)result;
				break;
			}
			reason = SSL_get_error(tls->ssl, result);
			if (reason == SSL_ERROR_WANT_READ) {
				error = tls_wait_socket(tls->descriptor, POLLIN, deadline, tls->cancel);
				if (error != 0) {
					tls->failed = 1;
					return error;
				}
				continue;
			}
			if (reason == SSL_ERROR_WANT_WRITE) {
				error = tls_wait_socket(tls->descriptor, POLLOUT, deadline, tls->cancel);
				if (error != 0) {
					tls->failed = 1;
					return error;
				}
				continue;
			}
			if (reason == SSL_ERROR_SYSCALL && errno == EINTR)
				continue;
			tls->failed = 1;
			return ECONNRESET;
		}
	}

	/* Succeeded: all bytes were written. */
	return 0;
}

/*
 * Reads up to room bytes from a connected TLS session before deadline.
 *
 * Sets *got to the bytes read, or 0 with *end set to 1 on clean TLS
 * close_notify.  Returns 0 on data or clean close, ECANCELED on cancellation,
 * ETIMEDOUT on deadline expiry, or ECONNRESET on unclean close or error.
 */
int
ol_tls_read(
	struct ol_tls *tls,
	void *bytes,
	size_t room,
	int64_t deadline,
	size_t *got,
	int *end)
{
	int chunk;
	int result;
	int reason;
	int canceled;
	int error;

	/* Refuses invalid arguments. */
	if (tls == NULL || tls->ssl == NULL || bytes == NULL || room == 0U || got == NULL || end == NULL)
		return EINVAL;

	/* Initializes the output counters before reading. */
	*got = 0U;
	*end = 0;

	/* Stops immediately when cancellation is already set. */
	canceled = ol_cancel_is_set(tls->cancel);
	if (canceled != 0) {
		tls->failed = 1;
		return ECANCELED;
	}

	/* Caps one SSL_read call to INT_MAX. */
	chunk = INT_MAX;
	if (room < (size_t)chunk)
		chunk = (int)room;

	/* Repeats across WANT_READ, WANT_WRITE and EINTR until data, clean EOF or error. */
	for (;;) {
		canceled = ol_cancel_is_set(tls->cancel);
		if (canceled != 0) {
			tls->failed = 1;
			return ECANCELED;
		}
		ERR_clear_error();
		result = SSL_read(tls->ssl, bytes, chunk);
		if (result > 0) {
			*got = (size_t)result;
			return 0;
		}
		reason = SSL_get_error(tls->ssl, result);
		if (reason == SSL_ERROR_ZERO_RETURN) {
			tls->eof_seen = 1;
			*end = 1;
			return 0;
		}
		if (reason == SSL_ERROR_WANT_READ) {
			error = tls_wait_socket(tls->descriptor, POLLIN, deadline, tls->cancel);
			if (error != 0) {
				tls->failed = 1;
				return error;
			}
			continue;
		}
		if (reason == SSL_ERROR_WANT_WRITE) {
			error = tls_wait_socket(tls->descriptor, POLLOUT, deadline, tls->cancel);
			if (error != 0) {
				tls->failed = 1;
				return error;
			}
			continue;
		}
		if (reason == SSL_ERROR_SYSCALL && errno == EINTR)
			continue;
		tls->failed = 1;
		return ECONNRESET;
	}
}

/*
 * Reports whether tls is still open and has no buffered or arriving bytes.
 *
 * Returns 1 when idle and reusable, or 0 when closed, errored or readable.
 */
int
ol_tls_idle(
	struct ol_tls *tls)
{
	struct pollfd watched;
	int pending;
	int ready;

	/* A missing, closed or previously failed session is never idle. */
	if (tls == NULL || tls->ssl == NULL || tls->descriptor < 0)
		return 0;
	if (tls->failed != 0 || tls->eof_seen != 0)
		return 0;

	/* Any buffered decrypted TLS bytes mean unread data arrived. */
	pending = SSL_pending(tls->ssl);
	if (pending > 0)
		return 0;

	/* Polls with zero timeout to confirm neither data nor EOF/HUP/ERR is pending. */
	for (;;) {
		watched.fd = tls->descriptor;
		watched.events = POLLIN;
		watched.revents = 0;
		ready = poll(&watched, 1U, 0);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			return 0;
		}
		if (ready == 0)
			return 1;
		return 0;
	}
}

/*
 * Shuts down the TLS session, closes the socket and frees tls; safe with NULL.
 */
void
ol_tls_close(
	struct ol_tls *tls)
{
	/* Ignores a missing handle. */
	if (tls == NULL)
		return;

	/* Sends close_notify only on healthy connections before releasing SSL state. */
	if (tls->ssl != NULL) {
		if (tls->failed == 0)
			(void)SSL_shutdown(tls->ssl);
		SSL_free(tls->ssl);
	}
	if (tls->descriptor >= 0)
		(void)close(tls->descriptor);
	free(tls);
}

/* Marks a file descriptor non-blocking and close-on-exec. */
static int
tls_set_fd_flags(
	int descriptor)
{
	int flags;
	int status;

	/* Adds O_NONBLOCK to the descriptor status flags. */
	flags = fcntl(descriptor, F_GETFL, 0);
	if (flags < 0)
		return errno;
	status = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
	if (status != 0)
		return errno;

	/* Marks the descriptor close-on-exec so child processes do not inherit it. */
	status = fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	if (status != 0)
		return errno;

	/* Succeeded: descriptor flags configured. */
	return 0;
}

/* Returns milliseconds remaining until deadline, or 0 once expired. */
static int
tls_remaining_ms(
	int64_t deadline)
{
	int64_t now;
	int64_t left;

	/* Computes the remaining time clamped to int range. */
	now = ol_clock_ms();
	if (now >= deadline)
		return 0;
	left = deadline - now;
	if (left > INT_MAX)
		left = INT_MAX;

	/* Succeeded: positive milliseconds left. */
	return (int)left;
}

/* Waits for socket events or cancellation until deadline; 0 ready, ECANCELED, ETIMEDOUT or errno. */
static int
tls_wait_socket(
	int descriptor,
	short events,
	int64_t deadline,
	struct ol_cancel *cancel)
{
	struct pollfd watched[2];
	nfds_t count;
	int timeout;
	int ready;
	int canceled;

	/* Repeats poll across EINTR while watching both socket and cancellation pipe. */
	for (;;) {
		canceled = ol_cancel_is_set(cancel);
		if (canceled != 0)
			return ECANCELED;
		timeout = tls_remaining_ms(deadline);
		if (timeout <= 0)
			return ETIMEDOUT;
		watched[0].fd = descriptor;
		watched[0].events = events;
		watched[0].revents = 0;
		count = 1U;
		if (cancel != NULL) {
			watched[1].fd = cancel->read_fd;
			watched[1].events = POLLIN;
			watched[1].revents = 0;
			count = 2U;
		}
		ready = poll(watched, count, timeout);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (ready == 0) {
			canceled = ol_cancel_is_set(cancel);
			if (canceled != 0)
				return ECANCELED;
			return ETIMEDOUT;
		}
		if (count == 2U && (watched[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0)
			return ECANCELED;
		canceled = ol_cancel_is_set(cancel);
		if (canceled != 0)
			return ECANCELED;
		return 0;
	}
}

/* Checks whether a host string contains control characters, DEL or spaces. */
static int
tls_host_has_controls(
	const char *text)
{
	const unsigned char *cursor;

	/* Rejects any ASCII control, space, DEL or non-ASCII byte in a host name. */
	for (cursor = (const unsigned char *)text; *cursor != '\0'; cursor++) {
		if (*cursor <= 0x20U || *cursor >= 0x7fU)
			return 1;
	}

	/* Succeeded: host contains only visible ASCII bytes. */
	return 0;
}

/* Reports whether host is a literal IPv4 or IPv6 address (1) or a DNS name (0). */
static int
tls_host_is_ip(
	const char *host)
{
	unsigned char address[16];
	int parsed;

	/* Tests IPv4 first, then IPv6. */
	parsed = inet_pton(AF_INET, host, address);
	if (parsed == 1)
		return 1;
	parsed = inet_pton(AF_INET6, host, address);
	if (parsed == 1)
		return 1;

	/* Reports a DNS host name. */
	return 0;
}

/* Reports whether a cached SSL_CTX entry still matches the CA file's stat snapshot. */
static int
tls_stat_matches(
	const struct tls_ctx_entry *entry,
	const struct stat *info)
{
	/* Compares device, inode, size and nanosecond mtime to catch in-place or replaced files. */
	if (entry->dev != info->st_dev)
		return 0;
	if (entry->ino != info->st_ino)
		return 0;
	if (entry->size != info->st_size)
		return 0;
	if (entry->mtime_sec != (int64_t)info->st_mtim.tv_sec)
		return 0;
	if (entry->mtime_nsec != (int64_t)info->st_mtim.tv_nsec)
		return 0;

	/* Succeeded: the CA file has not changed since this context was loaded. */
	return 1;
}

/* Creates a fresh strict TLS 1.2+ client context loaded with the CA bundle at path. */
static int
tls_build_ctx(
	const char *path,
	SSL_CTX **out_ctx)
{
	SSL_CTX *ctx;
	int result;

	/* Allocates the context enforcing TLS 1.2 or newer. */
	ERR_clear_error();
	ctx = SSL_CTX_new(TLS_client_method());
	if (ctx == NULL)
		return ENOMEM;
	result = (int)SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
	if (result != 1) {
		SSL_CTX_free(ctx);
		return ECONNABORTED;
	}

	/* Enforces strict peer verification with no callback override. */
	SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);

	/* Loads the CA trust anchors directly from path without reading environment variables. */
	result = SSL_CTX_load_verify_locations(ctx, path, NULL);
	if (result != 1) {
		SSL_CTX_free(ctx);
		return ECONNABORTED;
	}

	/* Succeeded: verified TLS context is ready. */
	*out_ctx = ctx;
	return 0;
}

/* Returns a new SSL object from the cached SSL_CTX for ca_file, rebuilding on file change. */
static int
tls_acquire_ssl(
	const char *ca_file,
	SSL **out_ssl)
{
	struct stat info;
	const char *path;
	SSL_CTX *fresh_ctx;
	SSL_CTX *old_ctx;
	SSL *ssl;
	char *fresh_path;
	char *old_path;
	size_t path_len;
	size_t index;
	size_t target;
	uint64_t oldest_used;
	int matched;
	int found_same;
	int status;
	int error;

	/* Defaults NULL or empty ca_file to the system CA bundle path. */
	path = TLS_DEFAULT_CA_FILE;
	if (ca_file != NULL && ca_file[0] != '\0')
		path = ca_file;

	/* Reads the CA file's metadata so cache hits verify freshness without reloading PEMs. */
	status = stat(path, &info);
	if (status != 0 || !S_ISREG(info.st_mode))
		return ECONNABORTED;

	/* Looks up an up-to-date cached context under the process-wide cache lock. */
	ssl = NULL;
	(void)pthread_mutex_lock(&tls_ctx_lock);

	for (index = 0U; index < TLS_CTX_CACHE_MAX; index++) {
		if (tls_ctx_cache[index].in_use == 0)
			continue;
		matched = strcmp(tls_ctx_cache[index].path, path);
		if (matched != 0)
			continue;
		matched = tls_stat_matches(&tls_ctx_cache[index], &info);
		if (matched != 0) {
			tls_ctx_clock++;
			tls_ctx_cache[index].last_used = tls_ctx_clock;
			ssl = SSL_new(tls_ctx_cache[index].ctx);
			(void)pthread_mutex_unlock(&tls_ctx_lock);
			if (ssl == NULL)
				return ENOMEM;
			*out_ssl = ssl;
			return 0;
		}
		break;
	}

	(void)pthread_mutex_unlock(&tls_ctx_lock);

	/* Builds a new context outside the lock so disk reads and PEM parsing do not block peers. */
	fresh_ctx = NULL;
	error = tls_build_ctx(path, &fresh_ctx);
	if (error != 0)
		return error;

	/* Copies the CA file path for storage in the cache table. */
	path_len = strlen(path);
	fresh_path = malloc(path_len + 1U);
	if (fresh_path == NULL) {
		SSL_CTX_free(fresh_ctx);
		return ENOMEM;
	}
	memcpy(fresh_path, path, path_len + 1U);

	/* Installs or updates the cached context and creates the SSL while holding the lock. */
	old_ctx = NULL;
	old_path = NULL;
	found_same = 0;
	target = TLS_CTX_CACHE_MAX;
	oldest_used = UINT64_MAX;
	(void)pthread_mutex_lock(&tls_ctx_lock);

	for (index = 0U; index < TLS_CTX_CACHE_MAX; index++) {
		if (tls_ctx_cache[index].in_use == 0) {
			if (target == TLS_CTX_CACHE_MAX)
				target = index;
			continue;
		}
		matched = strcmp(tls_ctx_cache[index].path, path);
		if (matched == 0) {
			target = index;
			found_same = 1;
			break;
		}
	}

	/* Uses an already-updated entry if another thread loaded the same file version first. */
	if (found_same != 0) {
		matched = tls_stat_matches(&tls_ctx_cache[target], &info);
		if (matched != 0) {
			tls_ctx_clock++;
			tls_ctx_cache[target].last_used = tls_ctx_clock;
			ssl = SSL_new(tls_ctx_cache[target].ctx);
			(void)pthread_mutex_unlock(&tls_ctx_lock);
			SSL_CTX_free(fresh_ctx);
			free(fresh_path);
			if (ssl == NULL)
				return ENOMEM;
			*out_ssl = ssl;
			return 0;
		}
		old_ctx = tls_ctx_cache[target].ctx;
		old_path = fresh_path;
		tls_ctx_cache[target].ctx = fresh_ctx;
		tls_ctx_cache[target].dev = info.st_dev;
		tls_ctx_cache[target].ino = info.st_ino;
		tls_ctx_cache[target].size = info.st_size;
		tls_ctx_cache[target].mtime_sec = (int64_t)info.st_mtim.tv_sec;
		tls_ctx_cache[target].mtime_nsec = (int64_t)info.st_mtim.tv_nsec;
		tls_ctx_clock++;
		tls_ctx_cache[target].last_used = tls_ctx_clock;
		ssl = SSL_new(tls_ctx_cache[target].ctx);
	} else {
		/* Evicts the least recently used slot when all cache slots are occupied. */
		if (target == TLS_CTX_CACHE_MAX) {
			for (index = 0U; index < TLS_CTX_CACHE_MAX; index++) {
				if (tls_ctx_cache[index].last_used <= oldest_used) {
					oldest_used = tls_ctx_cache[index].last_used;
					target = index;
				}
			}
			old_ctx = tls_ctx_cache[target].ctx;
			old_path = tls_ctx_cache[target].path;
		}
		tls_ctx_cache[target].in_use = 1;
		tls_ctx_cache[target].path = fresh_path;
		tls_ctx_cache[target].ctx = fresh_ctx;
		tls_ctx_cache[target].dev = info.st_dev;
		tls_ctx_cache[target].ino = info.st_ino;
		tls_ctx_cache[target].size = info.st_size;
		tls_ctx_cache[target].mtime_sec = (int64_t)info.st_mtim.tv_sec;
		tls_ctx_cache[target].mtime_nsec = (int64_t)info.st_mtim.tv_nsec;
		tls_ctx_clock++;
		tls_ctx_cache[target].last_used = tls_ctx_clock;
		ssl = SSL_new(tls_ctx_cache[target].ctx);
	}

	(void)pthread_mutex_unlock(&tls_ctx_lock);

	/* Drops the replaced or evicted context reference after leaving the lock. */
	if (old_ctx != NULL)
		SSL_CTX_free(old_ctx);
	if (old_path != NULL)
		free(old_path);
	if (ssl == NULL)
		return ENOMEM;

	/* Succeeded: SSL object holds a reference to the verified context. */
	*out_ssl = ssl;
	return 0;
}

/* Connects one resolved address non-blockingly before deadline; 0 with *out_fd or errno. */
static int
tls_connect_one(
	const struct addrinfo *address,
	int64_t deadline,
	struct ol_cancel *cancel,
	int *out_fd)
{
	int descriptor;
	int status;
	int socket_error;
	socklen_t error_size;
	int error;

	/* Opens the socket and marks it non-blocking and close-on-exec. */
	descriptor = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
	if (descriptor < 0)
		return errno;
	error = tls_set_fd_flags(descriptor);
	if (error != 0) {
		(void)close(descriptor);
		return error;
	}

	/* Initiates the non-blocking TCP connection. */
	for (;;) {
		status = connect(descriptor, address->ai_addr, address->ai_addrlen);
		if (status == 0) {
			*out_fd = descriptor;
			return 0;
		}
		if (errno == EINTR)
			continue;
		if (errno != EINPROGRESS) {
			error = errno;
			(void)close(descriptor);
			return error;
		}
		break;
	}

	/* Waits for connect completion or cancellation before the address deadline. */
	error = tls_wait_socket(descriptor, POLLOUT, deadline, cancel);
	if (error != 0) {
		(void)close(descriptor);
		return error;
	}

	/* Reads the asynchronous connect result from the socket. */
	socket_error = 0;
	error_size = sizeof(socket_error);
	status = getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &socket_error, &error_size);
	if (status != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	if (socket_error != 0) {
		(void)close(descriptor);
		return socket_error;
	}

	/* Succeeded: TCP connection is established. */
	*out_fd = descriptor;
	return 0;
}

/* Resolves host and port and connects to the first reachable address within the deadlines. */
static int
tls_connect_host(
	const char *host,
	unsigned port,
	int64_t total_deadline,
	struct ol_cancel *cancel,
	int *out_fd)
{
	struct addrinfo hints;
	struct addrinfo *list;
	struct addrinfo *cursor;
	char port_text[16];
	int64_t per_deadline;
	int64_t now;
	int resolved;
	int canceled;
	int last_error;
	int error;

	/* Checks cancellation before resolving the host name. */
	canceled = ol_cancel_is_set(cancel);
	if (canceled != 0)
		return ECANCELED;

	/* Resolves stream addresses for any address family. */
	(void)snprintf(port_text, sizeof(port_text), "%u", port);
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	list = NULL;
	resolved = getaddrinfo(host, port_text, &hints, &list);
	if (resolved != 0 || list == NULL)
		return EHOSTUNREACH;

	/* Tries each address for up to 10 seconds within the overall deadline. */
	last_error = EHOSTUNREACH;
	for (cursor = list; cursor != NULL; cursor = cursor->ai_next) {
		canceled = ol_cancel_is_set(cancel);
		if (canceled != 0) {
			last_error = ECANCELED;
			break;
		}
		now = ol_clock_ms();
		if (now >= total_deadline) {
			last_error = ETIMEDOUT;
			break;
		}
		per_deadline = now + OL_TLS_CONNECT_MS;
		if (per_deadline > total_deadline)
			per_deadline = total_deadline;
		error = tls_connect_one(cursor, per_deadline, cancel, out_fd);
		if (error == 0) {
			freeaddrinfo(list);
			return 0;
		}
		last_error = error;
		if (error == ECANCELED)
			break;
	}

	/* Releases the address list and avoids confusing transport errors with HTTP framing errors. */
	freeaddrinfo(list);
	if (last_error == EPROTO || last_error == EMSGSIZE)
		last_error = ECONNREFUSED;
	return last_error;
}

/* Performs a strictly verified TLS 1.2+ handshake on descriptor before deadline. */
static int
tls_handshake(
	int descriptor,
	const char *host,
	const char *ca_file,
	int64_t deadline,
	struct ol_cancel *cancel,
	SSL **out_ssl)
{
	SSL *ssl;
	X509_VERIFY_PARAM *param;
	long verified;
	int is_ip;
	int result;
	int reason;
	int canceled;
	int error;

	/* Acquires an SSL session from the cached verified context for ca_file. */
	ssl = NULL;
	error = tls_acquire_ssl(ca_file, &ssl);
	if (error != 0)
		return error;

	/* Binds the non-blocking TCP socket to the SSL object. */
	result = SSL_set_fd(ssl, descriptor);
	if (result != 1) {
		SSL_free(ssl);
		return ECONNABORTED;
	}

	/* Configures peer identity verification for either a literal IP address or a DNS name. */
	is_ip = tls_host_is_ip(host);
	if (is_ip != 0) {
		param = SSL_get0_param(ssl);
		if (param == NULL) {
			SSL_free(ssl);
			return ECONNABORTED;
		}
		result = X509_VERIFY_PARAM_set1_ip_asc(param, host);
		if (result != 1) {
			SSL_free(ssl);
			return ECONNABORTED;
		}
	} else {
		result = (int)SSL_set_tlsext_host_name(ssl, host);
		if (result != 1) {
			SSL_free(ssl);
			return ECONNABORTED;
		}
		result = SSL_set1_host(ssl, host);
		if (result != 1) {
			SSL_free(ssl);
			return ECONNABORTED;
		}
	}

	/* Drives the non-blocking handshake until completion, cancellation or deadline. */
	for (;;) {
		canceled = ol_cancel_is_set(cancel);
		if (canceled != 0) {
			SSL_free(ssl);
			return ECANCELED;
		}
		ERR_clear_error();
		result = SSL_connect(ssl);
		if (result == 1)
			break;
		reason = SSL_get_error(ssl, result);
		if (reason == SSL_ERROR_WANT_READ) {
			error = tls_wait_socket(descriptor, POLLIN, deadline, cancel);
			if (error != 0) {
				SSL_free(ssl);
				return error;
			}
			continue;
		}
		if (reason == SSL_ERROR_WANT_WRITE) {
			error = tls_wait_socket(descriptor, POLLOUT, deadline, cancel);
			if (error != 0) {
				SSL_free(ssl);
				return error;
			}
			continue;
		}
		if (reason == SSL_ERROR_SYSCALL && errno == EINTR)
			continue;
		SSL_free(ssl);
		return ECONNABORTED;
	}

	/* Confirms the final peer verification outcome before sending application bytes. */
	verified = SSL_get_verify_result(ssl);
	if (verified != X509_V_OK) {
		(void)SSL_shutdown(ssl);
		SSL_free(ssl);
		return ECONNABORTED;
	}

	/* Succeeded: verified TLS session is ready. */
	*out_ssl = ssl;
	return 0;
}

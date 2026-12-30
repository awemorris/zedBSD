/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The harness of the host tests of the SMB client: a fake server
 * (tests/smb-server-fake.py) run as a child, a socket loop around one
 * client, the server's log and the count of the checks.
 */

#ifndef TESTS_SMB_CLIENT_LINK_H
#define TESTS_SMB_CLIENT_LINK_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "userland/base/libsmbclient/smb-client-private.h"

/* The password of the accounts, and of the ones with other alphabets (UTF-8). */
#define PASSWORD		"Xq7-amber-kettle"
#define PASSWORD_JAPANESE	"\xe3\x81\xb1\xe3\x81\x99\xe3\x82\x8f\xe3\x83\xbc\xe3\x81\xa9"
#define PASSWORD_CYRILLIC	"\xd0\xbf\xd0\xb0\xd1\x80\xd0\xbe\xd0\xbb\xd1\x8c"

/* How long one request, and the end of the server, may take. */
#define WAIT_SECONDS		10

/* Any reply, for link_run; a ready session has id 0. */
#define ANY_ID			0xffffffffU

/* The most server arguments of one start. */
#define ARGUMENTS_MAX		32

/* The most bytes of a path and of the server's log. */
#define PATH_ROOM		512U
#define LOG_ROOM		(4U * 1024U * 1024U)

/* A server that runs: its process, the pipe that ends it, its port and its log. */
struct server {
	pid_t pid;
	int input;
	int port;
	char log[PATH_ROOM];
};

/* A client and its socket, with the bytes received and not yet taken.  chunk is 0 for random pieces. */
struct link {
	struct smb_client *client;
	int fd;
	uint8_t buffer[8192];
	size_t have;
	size_t chunk;
};

/* How many checks ran and how many failed. */
extern unsigned long checks;
extern unsigned long failures;

/* The fake server, the directory of the run and the share it serves; a test sets them before the first start. */
extern const char *server_script;
extern const char *directory;
extern char share_option[PATH_ROOM];

/* The number of the next server's log. */
extern unsigned servers;

/* The name of the test that runs, for a failure. */
extern char context[512];

void check(int condition, const char *what);
void server_start(struct server *server, const char *const *arguments);
void server_stop(struct server *server);
char *log_read(const struct server *server);
int log_has(const struct server *server, const char *text);
int log_last(const struct server *server, const char *word, char *line, size_t size);
unsigned log_count(const struct server *server, const char *word);
int link_open(struct link *link, const struct server *server, const struct smb_client_options *options);
void link_close(struct link *link);
void link_flush(struct link *link);
int link_read(struct link *link);
void link_feed(struct link *link);
int link_run(struct link *link, uint32_t id, struct smb_client_reply *reply);
void options_default(struct smb_client_options *options);
int tree_ask(struct link *link, const char *share, struct smb_client_reply *reply);
int tree_end_ask(struct link *link, uint32_t tree, struct smb_client_reply *reply);

#endif

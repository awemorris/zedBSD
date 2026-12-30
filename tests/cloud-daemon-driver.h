/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the tests of the whole cloudsync daemon share
 * (tests/cloud-run-host-test.c, tests/cloud-control-host-test.c): the fake
 * services, a case's home and accounts, the daemon run as a child, and the
 * programs' operations inside it.
 */

#ifndef CLOUD_DAEMON_DRIVER_H
#define CLOUD_DAEMON_DRIVER_H

#include "userland/desktop/libonline/control.h"

#include <stdint.h>
#include <sys/types.h>

#define ID_A		"11111111111111111111111111111111"
#define ID_B		"22222222222222222222222222222222"
#define OP_MOUNTS	(OL_OP_KIND_BASE + 2U)
#define ANSWER_MS	20000
#define LINE_ROOM	8192U

/* One daemon run by the test: its process and the pipes of its operations. */
struct child {
	pid_t pid;
	int to;
	int from;
	char buffer[LINE_ROOM];
	size_t held;
};

/* One case's home and the daemon's account file. */
struct place {
	char home[256];
	char runtime[300];
	char sock[300];
	char accounts[300];
	char mount[300];
};

/* Set by the test's main from its arguments. */
extern const char *self_path;
extern const char *fake_acct_path;
extern const char *homes_path;
extern const char *ca_path;
extern unsigned graph_port;
extern unsigned graph_ctrl;
extern unsigned google_port;
extern unsigned google_ctrl;
extern int failures;

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

int cloudsync_main(int argc, char **argv);

void check(int condition, int line, const char *text);
int64_t mono_ms(void);
void sleep_ms(int milliseconds);
char *ctrl_http(unsigned port, const char *method, const char *path, const char *body);
void ctrl_post(unsigned port, const char *path, const char *body);
void seed_graph(void);
void seed_google(void);
void cut_service(unsigned port, int cut);
int server_file(unsigned ctrl, int google, const char *name, int64_t *size);
int wait_server_file(unsigned ctrl, int google, const char *name, int64_t size, int timeout_ms);
int wait_server_gone(unsigned ctrl, int google, const char *name, int timeout_ms);
int64_t server_requests(unsigned ctrl);
void make_place(struct place *place, const char *mount_name, const char *accounts);
void write_text(const char *path, const char *text);
pid_t start_accountd(const struct place *place);
void start_daemon(struct child *child, const struct place *place, const char *busy);
int stop_daemon(struct child *child);
void kill_daemon(struct child *child);
void send_line(struct child *child, const char *format, ...);
int read_answer(struct child *child, char *answer, size_t room, int timeout_ms);
int command(struct child *child, char *answer, size_t room, const char *format, ...);
void expect_cat(struct child *child, const char *mount, const char *name, const char *want);
void wait_mounted(struct child *child, const char *mount);
struct ol_watch *open_watch(const struct place *place);
int wait_phase(struct ol_watch *watch, const char *id, const char *phase, int timeout_ms);
int control(struct ol_watch *watch, unsigned op, const char *json, char **answer);
int control_error(const char *json);
void daemon_script(void);

#endif

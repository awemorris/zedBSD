/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Settings' machine queries of KL_MACHINE_TIME_ZONE and
 * KL_MACHINE_INSTALL (machine.c, media.c, page-updates.c, page-date-time.c):
 *   1. Asynchronous KL_MACHINE_INSTALL answer with KL_MACHINE_INSTALL_MEDIUM
 *      sets app->install_offered and app->dirty (and separates old and new
 *      parts into distinct queries).
 *   2. ENOTSUP on the new parts (both synchronous and asynchronous) leaves
 *      About working and never queries the unsupported parts a second time.
 *   3. Updates page reads its version from the install answer and re-queries
 *      KL_MACHINE_INSTALL after an upgrade completes, updating u->current.
 *   4. ENODEV / missing answers leave fallback UI values intact and retry.
 *
 * Build and run, from the top of the tree:
 *   sh tests/settings-machine-install-host-test.sh
 */

#include "settings.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_QUERIES	32
#define MAX_RESULTS	32

struct query_record {
	uint32_t request;
	unsigned what;
};

struct result_record {
	uint32_t request;
	int error;
};

static int checks;
static int failures;

static int fake_system_marker;
static int fake_app_marker;
static int fake_proc_marker;

/* Fake desktop machine state driven by each test scenario. */
static unsigned stub_caps;
static int stub_sync_enotsup_new;
static uint32_t stub_next_request;
static struct query_record stub_queries[MAX_QUERIES];
static size_t stub_query_count;

static unsigned stub_changed;
static struct result_record stub_results[MAX_RESULTS];
static size_t stub_result_head;
static size_t stub_result_tail;

static uint32_t stub_serials[8];
static unsigned stub_known;
static struct kl_machine_about stub_about;
static struct kl_machine_install stub_install;
static char stub_time_zone[KL_MACHINE_TIME_ZONE_MAX];

static const char *stub_proc_lines[4];
static size_t stub_proc_line_index;
static size_t stub_proc_line_count;
static int stub_proc_closed;

static void
check(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static void
stub_reset(void)
{
	stub_caps = KL_SYSTEM_HAS_MACHINE;
	stub_sync_enotsup_new = 0;
	stub_next_request = 1U;
	memset(stub_queries, 0, sizeof(stub_queries));
	stub_query_count = 0U;

	stub_changed = 0U;
	memset(stub_results, 0, sizeof(stub_results));
	stub_result_head = 0U;
	stub_result_tail = 0U;

	memset(stub_serials, 0, sizeof(stub_serials));
	stub_known = 0U;
	memset(&stub_about, 0, sizeof(stub_about));
	memset(&stub_install, 0, sizeof(stub_install));
	memset(stub_time_zone, 0, sizeof(stub_time_zone));

	memset(stub_proc_lines, 0, sizeof(stub_proc_lines));
	stub_proc_line_index = 0U;
	stub_proc_line_count = 0U;
	stub_proc_closed = 0;
}

static void
stub_push_result(
	uint32_t request,
	int error)
{
	if (stub_result_tail < MAX_RESULTS) {
		stub_results[stub_result_tail].request = request;
		stub_results[stub_result_tail].error = error;
		stub_result_tail++;
	}
}

static int
serial_slot(
	unsigned part)
{
	switch (part) {
	case KL_MACHINE_ABOUT:
		return 0;
	case KL_MACHINE_FILESYSTEMS:
		return 1;
	case KL_MACHINE_USERS:
		return 2;
	case KL_MACHINE_LOGIN_LANGUAGE:
		return 3;
	case KL_MACHINE_MOUNTS:
		return 4;
	case KL_MACHINE_TIME_ZONE:
		return 5;
	case KL_MACHINE_INSTALL:
		return 6;
	default:
		return -1;
	}
}

/* Overrides for weak stubs in settings-host-stubs.c. */
struct kl_system *
kl_system_open(
	struct wl_display *display)
{
	(void)display;
	return (struct kl_system *)&fake_system_marker;
}

void
kl_system_close(
	struct kl_system *system)
{
	(void)system;
}

unsigned
kl_system_capabilities(
	const struct kl_system *system)
{
	(void)system;
	return stub_caps;
}

int
kl_system_dispatch(
	struct kl_system *system,
	unsigned *changed)
{
	(void)system;
	if (changed != NULL)
		*changed = stub_changed;
	stub_changed = 0U;
	return 0;
}

int
kl_system_take_result(
	struct kl_system *system,
	uint32_t *request,
	int *error)
{
	(void)system;
	if (stub_result_head >= stub_result_tail)
		return 0;
	if (request != NULL)
		*request = stub_results[stub_result_head].request;
	if (error != NULL)
		*error = stub_results[stub_result_head].error;
	stub_result_head++;
	return 1;
}

int
kl_system_machine_query(
	struct kl_system *system,
	unsigned what,
	uint32_t *request)
{
	uint32_t req;

	(void)system;
	if (stub_sync_enotsup_new &&
	    (what & (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL)) != 0U)
		return ENOTSUP;

	req = stub_next_request++;
	if (stub_query_count < MAX_QUERIES) {
		stub_queries[stub_query_count].request = req;
		stub_queries[stub_query_count].what = what;
		stub_query_count++;
	}
	if (request != NULL)
		*request = req;
	return 0;
}

uint32_t
kl_system_machine_serial(
	const struct kl_system *system,
	unsigned part)
{
	int slot;

	(void)system;
	slot = serial_slot(part);
	if (slot < 0)
		return 0U;
	return stub_serials[slot];
}

int
kl_system_machine_about(
	const struct kl_system *system,
	struct kl_machine_about *about)
{
	(void)system;
	if ((stub_known & KL_MACHINE_ABOUT) == 0U)
		return ENOENT;
	*about = stub_about;
	return 0;
}

int
kl_system_machine_install(
	const struct kl_system *system,
	struct kl_machine_install *install)
{
	(void)system;
	if ((stub_known & KL_MACHINE_INSTALL) == 0U)
		return ENOENT;
	*install = stub_install;
	return 0;
}

int
kl_system_machine_time_zone(
	const struct kl_system *system,
	char *name,
	size_t size)
{
	size_t length;

	(void)system;
	if ((stub_known & KL_MACHINE_TIME_ZONE) == 0U)
		return ENOENT;
	length = strlen(stub_time_zone);
	if (length + 1U > size) {
		name[0] = '\0';
		return ERANGE;
	}
	memcpy(name, stub_time_zone, length + 1U);
	return 0;
}

int
kl_process_start_admin(
	struct kl_app *app,
	struct kl_system *system,
	const struct kl_admin_options *options,
	struct kl_process **process)
{
	(void)app;
	(void)system;
	(void)options;
	*process = (struct kl_process *)&fake_proc_marker;
	return 0;
}

int
kl_process_read_line(
	struct kl_process *process,
	unsigned stream,
	char *line,
	size_t size)
{
	(void)process;
	if (stream != KL_PROCESS_OUTPUT || stub_proc_line_index >= stub_proc_line_count)
		return 0;
	(void)snprintf(line, size, "%s", stub_proc_lines[stub_proc_line_index]);
	stub_proc_line_index++;
	return 1;
}

unsigned
kl_process_exit(
	const struct kl_process *process,
	int *code)
{
	(void)process;
	if (code != NULL)
		*code = 0;
	return KL_PROCESS_EXITED;
}

void
kl_process_close(
	struct kl_process *process)
{
	(void)process;
	stub_proc_closed = 1;
}

static void
init_test_app(
	struct se_app *app,
	struct kl_text *text,
	struct kl_canvas *canvas,
	uint32_t *pixels)
{
	memset(app, 0, sizeof(*app));
	se_palette_set();
	app->now = 1000U;
	app->kl_app = (struct kl_app *)&fake_app_marker;
	se_look_open(app, NULL);
	se_ui_init(app, text, SE_PAGE_HOME);
	se_system_open(app, NULL);
	se_machine_open(app);
	(void)canvas;
	(void)pixels;
}

static void
test_install_offer_arrives(
	struct kl_text *text,
	struct kl_canvas *canvas,
	uint32_t *pixels)
{
	static struct se_app app;
	uint32_t new_req;
	size_t i;

	stub_reset();
	init_test_app(&app, text, canvas, pixels);
	se_welcome_start(&app);

	/* Startup asks old and new parts in separate queries, and install_offered starts at 0. */
	check(app.install_offered == 0, "install_offered starts 0 before answer");
	check(stub_query_count == 2U, "se_machine_open sends two separate queries");
	new_req = 0U;
	for (i = 0U; i < stub_query_count; i++) {
		unsigned has_old = stub_queries[i].what & (KL_MACHINE_ABOUT | KL_MACHINE_USERS | KL_MACHINE_LOGIN_LANGUAGE);
		unsigned has_new = stub_queries[i].what & (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL);
		check(!(has_old != 0U && has_new != 0U), "old and new parts are never mixed in one query");
		if (has_new != 0U)
			new_req = stub_queries[i].request;
	}
	check(new_req != 0U, "new parts query was sent");

	/* Asynchronous answer with KL_MACHINE_INSTALL_MEDIUM flips install_offered and marks dirty. */
	app.dirty = 0;
	stub_known |= KL_MACHINE_INSTALL | KL_MACHINE_TIME_ZONE;
	stub_install.flags = KL_MACHINE_INSTALL_MEDIUM;
	stub_serials[serial_slot(KL_MACHINE_INSTALL)] = 1U;
	stub_serials[serial_slot(KL_MACHINE_TIME_ZONE)] = 1U;
	stub_changed = KL_SYSTEM_CHANGED_MACHINE;
	stub_push_result(new_req, 0);
	se_system_poll(&app);
	check(app.install_offered == 1, "install_offered becomes 1 when medium flag arrives");
	check(app.dirty == 1, "app becomes dirty when install_offered changes");

	/* Drawing Welcome after answer includes the Install to this PC button. */
	se_ui_draw(&app, canvas);
	{
		int found = 0;
		int h;

		for (h = 0; h < app.hit_count; h++) {
			if (app.hits[h].kind == SE_HIT_CONTROL && app.hits[h].index == SE_WELCOME_INSTALL)
				found = 1;
		}
		check(found == 1, "Welcome draws Install to this PC control when offered");
	}

	se_look_close(&app);
	se_system_close(&app);
}

static void
test_enotsup_sync(
	struct kl_text *text,
	struct kl_canvas *canvas,
	uint32_t *pixels)
{
	static struct se_app app;
	size_t queries_before;

	stub_reset();
	stub_sync_enotsup_new = 1;
	init_test_app(&app, text, canvas, pixels);

	/* Old parts succeeded in their own query while new parts became unsupported. */
	check(stub_query_count == 1U, "sync ENOTSUP leaves legacy query active");
	check((app.machine.unsupported & (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL)) ==
	      (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL),
	      "sync ENOTSUP marks both new parts unsupported");

	/* About answer still arrives and populates About fields. */
	stub_known |= KL_MACHINE_ABOUT | KL_MACHINE_USERS | KL_MACHINE_LOGIN_LANGUAGE;
	(void)snprintf(stub_about.system, sizeof(stub_about.system), "%s", "zedBSD");
	stub_serials[serial_slot(KL_MACHINE_ABOUT)] = 1U;
	stub_serials[serial_slot(KL_MACHINE_USERS)] = 1U;
	stub_serials[serial_slot(KL_MACHINE_LOGIN_LANGUAGE)] = 1U;
	stub_changed = KL_SYSTEM_CHANGED_MACHINE;
	stub_push_result(stub_queries[0].request, 0);
	se_system_poll(&app);
	check(strcmp(app.about.system, "zedBSD") == 0, "About succeeds despite new-part sync ENOTSUP");

	/* Subsequent want, ask_now, and poll never query the unsupported parts again. */
	queries_before = stub_query_count;
	se_machine_want(&app, KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL);
	check(se_machine_ask_now(&app, KL_MACHINE_INSTALL) == 0U, "ask_now skips unsupported install");
	se_machine_poll(&app, app.now + 20000U);
	check(stub_query_count == queries_before, "unsupported parts are never asked a second time (sync)");
	check(se_machine_wait(&app) == -1, "no retry timer scheduled for unsupported parts (sync)");

	/* Fallback pages still render with expected defaults. */
	(void)se_updates_draw(&app, canvas, 20, 20, 600);
	check(strcmp(app.updates.current, "Unknown") == 0, "Updates shows Unknown under ENOTSUP");
	(void)se_date_time_draw(&app, canvas, 20, 20, 600);
	check(app.zone.chosen == se_timezone_find(se_timezone_guess(app.look.ui_language)),
	      "Date & Time shows language suggestion under ENOTSUP");
	check(app.install_offered == 0, "install_offered remains 0 under ENOTSUP");

	se_look_close(&app);
	se_system_close(&app);
}

static void
test_enotsup_async(
	struct kl_text *text,
	struct kl_canvas *canvas,
	uint32_t *pixels)
{
	static struct se_app app;
	uint32_t old_req;
	uint32_t new_req;
	size_t queries_before;
	size_t i;

	stub_reset();
	init_test_app(&app, text, canvas, pixels);

	old_req = 0U;
	new_req = 0U;
	for (i = 0U; i < stub_query_count; i++) {
		if ((stub_queries[i].what & KL_MACHINE_ABOUT) != 0U)
			old_req = stub_queries[i].request;
		if ((stub_queries[i].what & KL_MACHINE_INSTALL) != 0U)
			new_req = stub_queries[i].request;
	}

	/* Legacy query succeeds with About; new query fails asynchronously with ENOTSUP. */
	stub_known |= KL_MACHINE_ABOUT | KL_MACHINE_USERS | KL_MACHINE_LOGIN_LANGUAGE;
	(void)snprintf(stub_about.system, sizeof(stub_about.system), "%s", "zedBSD-async");
	stub_serials[serial_slot(KL_MACHINE_ABOUT)] = 1U;
	stub_serials[serial_slot(KL_MACHINE_USERS)] = 1U;
	stub_serials[serial_slot(KL_MACHINE_LOGIN_LANGUAGE)] = 1U;
	stub_changed = KL_SYSTEM_CHANGED_MACHINE;
	stub_push_result(old_req, 0);
	stub_push_result(new_req, ENOTSUP);
	se_system_poll(&app);

	check(strcmp(app.about.system, "zedBSD-async") == 0, "About succeeds when new query returns async ENOTSUP");
	check((app.machine.unsupported & (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL)) ==
	      (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL),
	      "async ENOTSUP marks both new parts unsupported");

	queries_before = stub_query_count;
	se_machine_poll(&app, app.now + 20000U);
	se_machine_want(&app, KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL);
	check(se_machine_ask_now(&app, KL_MACHINE_TIME_ZONE) == 0U, "ask_now skips unsupported time zone");
	check(stub_query_count == queries_before, "unsupported parts are never asked a second time (async)");
	check(se_machine_wait(&app) == -1, "no retry timer scheduled for unsupported parts (async)");

	se_look_close(&app);
	se_system_close(&app);
}

static void
test_updates_requery_after_upgrade(
	struct kl_text *text,
	struct kl_canvas *canvas,
	uint32_t *pixels)
{
	static struct se_app app;
	uint32_t install_req;
	uint32_t upgrade_req;
	size_t queries_before;
	size_t i;

	stub_reset();
	init_test_app(&app, text, canvas, pixels);

	install_req = 0U;
	for (i = 0U; i < stub_query_count; i++) {
		if ((stub_queries[i].what & KL_MACHINE_INSTALL) != 0U)
			install_req = stub_queries[i].request;
	}

	/* Deliver initial installed version 1.0.0. */
	stub_known |= KL_MACHINE_INSTALL | KL_MACHINE_TIME_ZONE;
	(void)snprintf(stub_install.release, sizeof(stub_install.release), "%s", "1.0.0");
	stub_install.flags = 0U;
	stub_serials[serial_slot(KL_MACHINE_INSTALL)] = 1U;
	stub_serials[serial_slot(KL_MACHINE_TIME_ZONE)] = 1U;
	stub_changed = KL_SYSTEM_CHANGED_MACHINE;
	stub_push_result(install_req, 0);
	se_system_poll(&app);

	se_ui_go(&app, SE_PAGE_UPDATES);
	(void)se_updates_draw(&app, canvas, 20, 20, 600);
	check(strcmp(app.updates.current, "1.0.0") == 0, "Updates shows initial release tag");
	check(app.install_offered == 0, "install_offered is 0 without medium flag");

	/* Start upgrade (UPDATES_INSTALL == 2) and finish with DONE upgraded. */
	queries_before = stub_query_count;
	se_updates_press(&app, 2);
	check(app.updates.proc != NULL && app.updates.state == SE_UPDATES_UPGRADING, "upgrade process started");

	stub_proc_lines[0] = "DONE upgraded";
	stub_proc_line_count = 1U;
	stub_proc_line_index = 0U;
	se_updates_process_event(&app, (struct kl_process *)&fake_proc_marker,
				 KL_PROCESS_READY_OUTPUT | KL_PROCESS_READY_EXIT);
	check(stub_proc_closed == 1 && app.updates.state == SE_UPDATES_DONE, "upgrade completed");
	check(stub_query_count == queries_before + 1U, "upgrade completion triggers a new machine query");
	upgrade_req = stub_queries[stub_query_count - 1U].request;
	check(stub_queries[stub_query_count - 1U].what == KL_MACHINE_INSTALL,
	      "post-upgrade query asks for KL_MACHINE_INSTALL");

	/* New release 1.0.1 arrives and updates app.updates.current + marks dirty. */
	app.dirty = 0;
	(void)snprintf(stub_install.release, sizeof(stub_install.release), "%s", "1.0.1");
	stub_serials[serial_slot(KL_MACHINE_INSTALL)] = 2U;
	stub_changed = KL_SYSTEM_CHANGED_MACHINE;
	stub_push_result(upgrade_req, 0);
	se_system_poll(&app);
	check(strcmp(app.updates.current, "1.0.1") == 0, "Updates replaces current version after upgrade answer");
	check(app.dirty == 1, "Updates version change marks app dirty");

	se_look_close(&app);
	se_system_close(&app);
}

static void
test_enodev_fallback_and_retry(
	struct kl_text *text,
	struct kl_canvas *canvas,
	uint32_t *pixels)
{
	static struct se_app app;
	uint32_t new_req;
	size_t queries_before;
	size_t i;

	stub_reset();
	init_test_app(&app, text, canvas, pixels);

	new_req = 0U;
	for (i = 0U; i < stub_query_count; i++) {
		if ((stub_queries[i].what & KL_MACHINE_INSTALL) != 0U)
			new_req = stub_queries[i].request;
	}

	/* ENODEV keeps fallback values and retries after 2 seconds. */
	stub_push_result(new_req, ENODEV);
	se_system_poll(&app);
	check(app.machine.unsupported == 0U, "ENODEV does not mark parts unsupported");
	check(se_machine_wait(&app) == 2000, "ENODEV schedules 2000ms retry");

	(void)se_updates_draw(&app, canvas, 20, 20, 600);
	check(strcmp(app.updates.current, "Unknown") == 0, "Updates shows Unknown on ENODEV");
	check(app.install_offered == 0, "install_offered stays 0 on ENODEV");

	queries_before = stub_query_count;
	app.now += 2000U;
	se_machine_poll(&app, app.now);
	check(stub_query_count == queries_before + 1U, "ENODEV retries after 2000ms");

	se_look_close(&app);
	se_system_close(&app);
}

int
main(void)
{
	static struct kl_text text;
	struct kl_canvas canvas;
	uint32_t *pixels;
	int error;

	kl_text_companions(
		"userland/desktop/fonts/mahora/Mahora-Bold.ttf",
		"userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	error = kl_text_open(&text, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", NULL);
	if (error != 0) {
		fprintf(stderr, "font open failed: %d\n", error);
		return 1;
	}
	pixels = calloc(1180U * 800U, sizeof(uint32_t));
	if (pixels == NULL)
		return 1;
	error = kl_canvas_init(&canvas, pixels, 1180U, 1180, 800);
	if (error != 0) {
		free(pixels);
		kl_text_close(&text);
		return 1;
	}

	test_install_offer_arrives(&text, &canvas, pixels);
	test_enotsup_sync(&text, &canvas, pixels);
	test_enotsup_async(&text, &canvas, pixels);
	test_updates_requery_after_upgrade(&text, &canvas, pixels);
	test_enodev_fallback_and_retry(&text, &canvas, pixels);

	kl_canvas_release(&canvas);
	free(pixels);
	kl_text_close(&text);

	if (failures != 0) {
		printf("settings-machine-install-host-test: %d of %d checks FAILED\n", failures, checks);
		printf("FAIL\n");
		return 1;
	}

	printf("settings-machine-install-host-test: %d checks\n", checks);
	printf("PASS\n");
	return 0;
}

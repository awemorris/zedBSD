/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The battery row's 2nd-level power-strategy menu (opened from status-panel.c),
 * and automatic AC / battery default strategy switching with per-source user
 * preference persistence in ~/.config/keiland/power.conf.
 *
 * The strategy itself is the backend's (kl_backend_power_strategy_get and
 * kl_backend_power_strategy_set of keiland-backend.h): on zedBSD the
 * kernel's thermal strategy, kept for the next start.  This file reads no
 * kernel header and calls no device.  Where the backend has no strategy
 * (Linux, FreeBSD: ENOTSUP) the menu offers no choice, and shows only its
 * title.
 *
 * The same is the Power Mode page of the system indicator's popup
 * (kwl_status_power_page, status-panel.c): the battery at the left and the
 * modes at the right, a press choosing one without closing the popup.
 */

#include "kwl.h"
#include "glass.h"
#include "status-page.h"
#include "text-wrap.h"
#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define POWER_MENU_WIDTH	236
#define POWER_MENU_PADDING	8
#define POWER_MENU_GAP		2
#define POWER_MENU_RADIUS	16.0f
#define POWER_MENU_MARGIN	8
#define POWER_ROW_TITLE_HEIGHT	30
#define POWER_ROW_ITEM_HEIGHT	36
#define POWER_ROW_LIT_RADIUS	10.0f
#define POWER_KEY_ESC		1U

#define POWER_CONF_FOLDER	".config/keiland"
#define POWER_CONF_FILE		"power.conf"
#define POWER_PATH_MAX		512U

/* A parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/*
 * The popup's page: its words' inset from a card's edge, the left pane's
 * height with a battery, the picture's middle and the baselines of the
 * charge and the state below its top, a wrapped line's height and the most
 * lines of it, and what a press of a mode asks.
 */
#define POWER_PAGE_INSET	10
#define POWER_PAGE_BATTERY	100
#define POWER_PAGE_PICTURE	24
#define POWER_PAGE_CHARGE	66
#define POWER_PAGE_STATE	90
#define POWER_PAGE_LINE		22
#define POWER_PAGE_LINES	3
#define POWER_PAGE_CHOOSE	1U

enum power_row_kind {
	POWER_ROW_TITLE = 0,
	POWER_ROW_SEPARATOR,
	POWER_ROW_STRATEGY
};

struct power_row {
	enum power_row_kind kind;
	uint32_t strategy;
	const char *label;
	int32_t y;
	int32_t height;
};

static struct {
	unsigned open;
	unsigned output;
	int32_t menu_x;
	int32_t menu_y;
	int32_t menu_height;
	struct power_row rows[6];
	unsigned row_count;
	int32_t hover_y;
	unsigned ac_strategy;
	unsigned battery_strategy;
	unsigned current_strategy;
	unsigned last_source;
	uint32_t last_set_gen;
	uint64_t init_ms;
	int boot_settled;
	/* The backend has no power strategy (ENOTSUP): the menu offers no choice of one. */
	int unsupported;
	int loaded;
	int io_busy;
	int pending_set;
	uint32_t pending_strategy;
	int pending_save;
	int pending_get;
	int pending_reconcile;
	uint32_t pending_wanted;
} power_view = {
	.ac_strategy = KL_BACKEND_POWER_STRATEGY_PERFORMANCE,
	.battery_strategy = KL_BACKEND_POWER_STRATEGY_BALANCED,
	.current_strategy = KL_BACKEND_POWER_STRATEGY_BALANCED,
	.last_source = KL_BACKEND_POWER_SOURCE_UNKNOWN
};

enum power_job_kind {
	POWER_JOB_GET = 0,
	POWER_JOB_SET,
	POWER_JOB_RECONCILE
};

struct power_io_job {
	struct kwl_lane_job lane;
	enum power_job_kind kind;
	uint32_t strategy;
	uint32_t ac_strategy;
	uint32_t battery_strategy;
	uint32_t last_set_gen;
	int save_conf;
	int rc;
	/* The backend answered ENOTSUP to the job's request: it has no strategy. */
	int unsupported;
	uint32_t out_strategy;
	uint32_t out_gen;
};

static void power_io_run(struct kwl_lane_job *lane);
static void power_io_done(void *context, struct kwl_lane_job *lane);
static void power_io_drop(struct kwl_lane_job *lane);
static void power_layout(struct kwl_server *server);
static const char *power_mode_label(uint32_t strategy);
static void power_choose(struct kwl_server *server, uint32_t strategy);
static const char *power_page_title(void);
static void power_page_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void power_page_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static void power_page_draw_battery(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area);
static void power_page_draw_modes(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area);
static unsigned power_page_wrap(struct kwl_server *server, int32_t width, size_t *start, size_t *length);
static void power_page_act(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);
static void power_page_opened(struct kwl_server *server);

/* The modes in the order they are listed. */
static const uint32_t power_modes[] = {
	KL_BACKEND_POWER_STRATEGY_POWERSAVE,
	KL_BACKEND_POWER_STRATEGY_BALANCED,
	KL_BACKEND_POWER_STRATEGY_PERFORMANCE
};

#define POWER_MODES		((unsigned)(sizeof(power_modes) / sizeof(power_modes[0])))

/* The Power Mode page of the system indicator's popup (status-panel.c): the battery at the left, the modes at the right. */
const struct kwl_status_page_ops kwl_status_power_page = {
	"power",
	"power",
	KWL_STATUS_SIDE,
	1U,
	power_page_title,
	power_page_layout,
	power_page_draw,
	power_page_act,
	NULL,
	NULL,
	NULL,
	power_page_opened,
	NULL,
	NULL,
	NULL,
	NULL
};

static const struct kwl_lane_ops power_io_ops = {
	power_io_run,
	power_io_done,
	power_io_drop
};

static const char *
power_strategy_name(
	uint32_t strategy)
{
	switch (strategy) {
	case KL_BACKEND_POWER_STRATEGY_POWERSAVE:
		return "powersave";
	case KL_BACKEND_POWER_STRATEGY_PERFORMANCE:
		return "performance";
	case KL_BACKEND_POWER_STRATEGY_BALANCED:
	default:
		return "balanced";
	}
}

static int
power_strategy_from_name(
	const char *name,
	unsigned *out)
{
	if (strcmp(name, "powersave") == 0) {
		*out = KL_BACKEND_POWER_STRATEGY_POWERSAVE;
		return 1;
	}
	if (strcmp(name, "balanced") == 0) {
		*out = KL_BACKEND_POWER_STRATEGY_BALANCED;
		return 1;
	}
	if (strcmp(name, "performance") == 0) {
		*out = KL_BACKEND_POWER_STRATEGY_PERFORMANCE;
		return 1;
	}
	return 0;
}

static void
power_conf_paths(
	char *folder,
	size_t folder_size,
	char *path,
	size_t path_size)
{
	const char *home;

	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		home = "/tmp";
	(void)snprintf(folder, folder_size, "%s/%s", home, POWER_CONF_FOLDER);
	(void)snprintf(path, path_size, "%s/%s", folder, POWER_CONF_FILE);
}

static void
power_conf_load(
	void)
{
	char folder[POWER_PATH_MAX];
	char path[POWER_PATH_MAX];
	char line[128];
	FILE *fp;

	if (power_view.loaded)
		return;
	power_view.loaded = 1;
	power_conf_paths(folder, sizeof(folder), path, sizeof(path));
	fp = fopen(path, "r");
	if (fp == NULL)
		return;
	while (fgets(line, (int)sizeof(line), fp) != NULL) {
		size_t len = strlen(line);
		unsigned val;
		while (len > 0U && (line[len - 1U] == '\n' || line[len - 1U] == '\r' || line[len - 1U] == ' '))
			line[--len] = '\0';
		if (strncmp(line, "ac=", 3U) == 0 && power_strategy_from_name(line + 3U, &val))
			power_view.ac_strategy = val;
		else if (strncmp(line, "battery=", 8U) == 0 && power_strategy_from_name(line + 8U, &val))
			power_view.battery_strategy = val;
	}
	(void)fclose(fp);
}

static void
power_conf_save_values(
	uint32_t ac_strategy,
	uint32_t battery_strategy)
{
	char folder[POWER_PATH_MAX];
	char path[POWER_PATH_MAX];
	char tmp[POWER_PATH_MAX];
	FILE *fp;
	const char *home;

	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		home = "/tmp";
	(void)snprintf(folder, sizeof(folder), "%s/.config", home);
	(void)mkdir(folder, 0755);
	power_conf_paths(folder, sizeof(folder), path, sizeof(path));
	(void)mkdir(folder, 0755);
	(void)snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	fp = fopen(tmp, "w");
	if (fp == NULL)
		return;
	(void)fprintf(fp, "ac=%s\nbattery=%s\n",
		      power_strategy_name(ac_strategy),
		      power_strategy_name(battery_strategy));
	(void)fclose(fp);
	(void)rename(tmp, path);
}

/*
 * Reads the strategy in force.  Returns 0, or -1 when it could not be read
 * (ENOTSUP in *unsupported when the system has no strategy at all).
 */
static int
power_get_kernel_strategy_sync(
	uint32_t *strategy_out,
	uint32_t *gen_out,
	int *unsupported)
{
	unsigned strategy;
	uint32_t generation;
	int error;

	strategy = 0U;
	generation = 0U;
	error = kl_backend_power_strategy_get(&strategy, &generation);
	if (error == ENOTSUP)
		*unsupported = 1;
	if (error != 0)
		return -1;
	if (strategy_out != NULL)
		*strategy_out = strategy;
	if (gen_out != NULL)
		*gen_out = generation;
	return 0;
}

/*
 * Gives the place on the desktop Power's menu and its shadow cover.
 * Returns 0 when it is closed.
 */
int
kwl_power_menu_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	memset(box, 0, sizeof(*box));
	if (!power_view.open)
		return 0;

	/* Laid out as it draws. */
	power_layout(server);
	kwl_overlay_box_add_shadowed(box, power_view.menu_x, power_view.menu_y, POWER_MENU_WIDTH, (uint32_t)power_view.menu_height, 6, 40);

	/* Succeeded: the menu's place. */
	return 1;
}

/*
 * Chooses a strategy, which the backend also keeps for the next start.
 * Returns 0, or -1 when it could not be chosen (as in power_get_kernel_strategy_sync).
 */
static int
power_set_kernel_strategy_sync(
	uint32_t strategy,
	uint32_t *gen_out,
	int *unsupported)
{
	uint32_t generation;
	int error;

	generation = 0U;
	error = kl_backend_power_strategy_set(strategy, &generation);
	if (error == ENOTSUP) {
		*unsupported = 1;
		return -1;
	}
	if (error == 0 && gen_out != NULL)
		*gen_out = generation;
	printf("KWL POWER thermal set strategy=%u rc=%d gen=%u\n", strategy, (error == 0) ? 0 : -1, generation);
	if (error != 0)
		return -1;
	return 0;
}

static void
power_io_run(
	struct kwl_lane_job *lane)
{
	struct power_io_job *job = (struct power_io_job *)lane;
	uint32_t kstrat = job->strategy;
	uint32_t kgen = 0U;

	job->rc = -1;
	job->unsupported = 0;
	job->out_strategy = job->strategy;
	job->out_gen = 0U;
	if (job->kind == POWER_JOB_GET) {
		if (power_get_kernel_strategy_sync(&kstrat, &kgen, &job->unsupported) == 0) {
			job->rc = 0;
			job->out_strategy = kstrat;
			job->out_gen = kgen;
		}
		return;
	}
	if (job->kind == POWER_JOB_RECONCILE) {
		if (power_get_kernel_strategy_sync(&kstrat, &kgen, &job->unsupported) == 0) {
			if (kgen != job->last_set_gen && kstrat != job->strategy) {
				if (power_set_kernel_strategy_sync(job->strategy, &kgen, &job->unsupported) == 0) {
					job->rc = 0;
					job->out_strategy = job->strategy;
					job->out_gen = kgen;
					return;
				}
			}
			job->rc = 0;
			job->out_strategy = kstrat;
			job->out_gen = kgen;
		}
		return;
	}
	if (power_set_kernel_strategy_sync(job->strategy, &kgen, &job->unsupported) == 0) {
		job->rc = 0;
		job->out_strategy = job->strategy;
		job->out_gen = kgen;
	} else if (power_get_kernel_strategy_sync(&kstrat, &kgen, &job->unsupported) == 0) {
		job->out_strategy = kstrat;
		job->out_gen = kgen;
	}
	if (job->save_conf)
		power_conf_save_values(job->ac_strategy, job->battery_strategy);
}

static void
power_io_dispatch(
	struct kwl_server *server,
	enum power_job_kind kind,
	uint32_t strategy,
	int save_conf)
{
	struct power_io_job *job;
	int error;

	if (power_view.io_busy) {
		if (kind == POWER_JOB_SET) {
			power_view.pending_set = 1;
			power_view.pending_strategy = strategy;
			if (save_conf)
				power_view.pending_save = 1;
		} else if (kind == POWER_JOB_RECONCILE) {
			power_view.pending_reconcile = 1;
			power_view.pending_wanted = strategy;
		} else {
			power_view.pending_get = 1;
		}
		return;
	}

	job = calloc(1U, sizeof(*job));
	if (job == NULL)
		return;
	job->kind = kind;
	job->strategy = strategy;
	job->ac_strategy = power_view.ac_strategy;
	job->battery_strategy = power_view.battery_strategy;
	job->last_set_gen = power_view.last_set_gen;
	job->save_conf = save_conf;

	power_view.io_busy = 1;
	error = kwl_io_device_submit(server, &job->lane, &power_io_ops, 0U);
	if (error != 0) {
		power_io_run(&job->lane);
		power_io_done(server, &job->lane);
	}
}

static void
power_io_done(
	void *context,
	struct kwl_lane_job *lane)
{
	struct kwl_server *server = context;
	struct power_io_job *job = (struct power_io_job *)lane;

	power_view.io_busy = 0;

	/* A backend with no strategy hides the menu's choices; one that answers again shows them. */
	if (job->unsupported != power_view.unsupported) {
		power_view.unsupported = job->unsupported;
		server->dirty = 1;
	}
	if (job->rc == 0) {
		if (job->kind == POWER_JOB_SET ||
		    (job->kind == POWER_JOB_RECONCILE && job->out_strategy == job->strategy))
			power_view.last_set_gen = job->out_gen;
		if (power_view.current_strategy != job->out_strategy) {
			power_view.current_strategy = job->out_strategy;
			server->dirty = 1;
		}
	} else if (job->out_gen != 0U && power_view.current_strategy != job->out_strategy) {
		power_view.current_strategy = job->out_strategy;
		server->dirty = 1;
	}
	free(job);

	if (power_view.pending_set) {
		uint32_t strat = power_view.pending_strategy;
		int save = power_view.pending_save;
		power_view.pending_set = 0;
		power_view.pending_save = 0;
		power_view.pending_reconcile = 0;
		power_view.pending_get = 0;
		power_io_dispatch(server, POWER_JOB_SET, strat, save);
	} else if (power_view.pending_reconcile) {
		uint32_t wanted = power_view.pending_wanted;
		power_view.pending_reconcile = 0;
		power_view.pending_get = 0;
		power_io_dispatch(server, POWER_JOB_RECONCILE, wanted, 0);
	} else if (power_view.pending_get) {
		power_view.pending_get = 0;
		power_io_dispatch(server, POWER_JOB_GET, 0U, 0);
	}
}

static void
power_io_drop(
	struct kwl_lane_job *lane)
{
	free(lane);
}

static void
power_add_row(
	enum power_row_kind kind,
	uint32_t strategy,
	const char *label,
	int32_t *top,
	int32_t height)
{
	struct power_row *row;

	if (power_view.row_count >= (unsigned)(sizeof(power_view.rows) / sizeof(power_view.rows[0])))
		return;
	row = &power_view.rows[power_view.row_count++];
	row->kind = kind;
	row->strategy = strategy;
	row->label = label;
	row->y = *top;
	row->height = height;
	*top += height + POWER_MENU_GAP;
}

static void
power_layout(
	struct kwl_server *server)
{
	struct kwl_plane_rect output;
	int32_t top;
	int32_t right;

	(void)kwl_output_rect(server, power_view.output, &output);
	right = output.x + (int32_t)output.width - POWER_MENU_MARGIN;
	power_view.menu_x = right - POWER_MENU_WIDTH;
	if (power_view.menu_x < output.x + POWER_MENU_MARGIN)
		power_view.menu_x = output.x + POWER_MENU_MARGIN;
	power_view.menu_y = output.y + KWL_GLASS_BAR + 8;

	power_view.row_count = 0U;
	top = POWER_MENU_PADDING;
	power_add_row(POWER_ROW_TITLE, 0U, kl_tr("Power Mode"), &top, POWER_ROW_TITLE_HEIGHT);

	/* A system with no power strategy offers no choice: the title alone. */
	if (power_view.unsupported) {
		power_view.menu_height = top + POWER_MENU_PADDING - POWER_MENU_GAP;
		return;
	}
	power_add_row(POWER_ROW_SEPARATOR, 0U, "", &top, 7);
	power_add_row(POWER_ROW_STRATEGY, KL_BACKEND_POWER_STRATEGY_POWERSAVE, kl_tr("Power Saving"), &top, POWER_ROW_ITEM_HEIGHT);
	power_add_row(POWER_ROW_STRATEGY, KL_BACKEND_POWER_STRATEGY_BALANCED, kl_tr("Balanced"), &top, POWER_ROW_ITEM_HEIGHT);
	power_add_row(POWER_ROW_STRATEGY, KL_BACKEND_POWER_STRATEGY_PERFORMANCE, kl_tr("Performance"), &top, POWER_ROW_ITEM_HEIGHT);
	power_view.menu_height = top + POWER_MENU_PADDING - POWER_MENU_GAP;
}

static const struct power_row *
power_row_at(
	int32_t x,
	int32_t y)
{
	unsigned index;

	if (!power_view.open)
		return NULL;
	if (x < power_view.menu_x || x >= power_view.menu_x + POWER_MENU_WIDTH)
		return NULL;
	for (index = 0U; index < power_view.row_count; index++) {
		const struct power_row *row = &power_view.rows[index];
		int32_t top = power_view.menu_y + row->y;
		if (row->kind != POWER_ROW_STRATEGY)
			continue;
		if (y >= top && y < top + row->height)
			return row;
	}
	return NULL;
}

void
kwl_power_menu_init(
	struct kwl_server *server)
{
	power_conf_load();
	power_view.init_ms = kwl_milliseconds();
	if (server->power.source == KL_BACKEND_POWER_SOURCE_AC) {
		power_view.last_source = KL_BACKEND_POWER_SOURCE_AC;
		power_io_dispatch(server, POWER_JOB_SET, power_view.ac_strategy, 0);
	} else if (server->power.source == KL_BACKEND_POWER_SOURCE_BATTERY) {
		power_view.last_source = KL_BACKEND_POWER_SOURCE_BATTERY;
		power_io_dispatch(server, POWER_JOB_SET, power_view.battery_strategy, 0);
	} else {
		power_io_dispatch(server, POWER_JOB_GET, 0U, 0);
	}
}

void
kwl_power_menu_tick(
	struct kwl_server *server)
{
	uint32_t wanted;

	if (power_view.boot_settled)
		return;
	if (kwl_milliseconds() - power_view.init_ms < 3000U)
		return;
	power_view.boot_settled = 1;
	if (server->power.source != KL_BACKEND_POWER_SOURCE_AC &&
	    server->power.source != KL_BACKEND_POWER_SOURCE_BATTERY)
		return;
	wanted = (server->power.source == KL_BACKEND_POWER_SOURCE_AC) ?
	    power_view.ac_strategy : power_view.battery_strategy;
	power_io_dispatch(server, POWER_JOB_RECONCILE, wanted, 0);
}

void
kwl_power_menu_source_changed(
	struct kwl_server *server,
	unsigned source)
{
	uint32_t wanted;

	power_conf_load();
	if (source != KL_BACKEND_POWER_SOURCE_AC &&
	    source != KL_BACKEND_POWER_SOURCE_BATTERY)
		return;
	wanted = (source == KL_BACKEND_POWER_SOURCE_AC) ?
	    power_view.ac_strategy : power_view.battery_strategy;
	if (source == power_view.last_source) {
		/* Re-apply once if boot-time rc `thermal restore` raced past init. */
		if (kwl_milliseconds() - power_view.init_ms < 15000U)
			power_io_dispatch(server, POWER_JOB_RECONCILE, wanted, 0);
		return;
	}
	power_view.last_source = source;
	power_io_dispatch(server, POWER_JOB_SET, wanted, 0);
	server->dirty = 1;
}

const char *
kwl_power_menu_strategy_label(
	void)
{
	const char *label;

	power_conf_load();
	label = power_mode_label(power_view.current_strategy);
	return label;
}

void
kwl_power_menu_open(
	struct kwl_server *server,
	unsigned slot)
{
	power_conf_load();
	power_io_dispatch(server, POWER_JOB_GET, 0U, 0);
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_POWER, "other");
	power_view.output = slot;
	power_view.open = 1U;
	power_view.hover_y = -1;
	server->dirty = 1;
}

void
kwl_power_menu_dismiss(
	struct kwl_server *server,
	const char *via)
{
	(void)via;
	if (!power_view.open)
		return;
	power_view.open = 0U;
	server->dirty = 1;
}

void
kwl_power_menu_close(
	void)
{
	power_view.open = 0U;
}

int
kwl_power_menu_is_open(
	void)
{
	return power_view.open ? 1 : 0;
}

unsigned
kwl_power_menu_open_output(
	void)
{
	if (!power_view.open)
		return KWL_PLANE_SLOTS;
	return power_view.output;
}

void
kwl_power_menu_draw(
	struct kwl_server *server,
	struct kwl_list *command)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float soft[4] = { 0.40f, 0.46f, 0.56f, 1.0f };
	static const float line[4] = { 0.12f, 0.16f, 0.24f, 0.16f };
	struct glass_shape shape;
	const struct power_row *over;
	unsigned index;

	if (!power_view.open || power_view.output != server->view_output)
		return;
	power_layout(server);

	glass_shape_init(&shape, (float)power_view.menu_x, (float)power_view.menu_y + 6.0f, (float)POWER_MENU_WIDTH, (float)power_view.menu_height);
	shape.quad[0] -= 40.0f;
	shape.quad[1] -= 40.0f;
	shape.quad[2] += 80.0f;
	shape.quad[3] += 80.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = POWER_MENU_RADIUS;
	shape.soft = 18.0f;
	shape.color[0] = 0.10f;
	shape.color[1] = 0.18f;
	shape.color[2] = 0.35f;
	shape.color[3] = 0.24f;
	glass_shape_draw(server, command, &shape);

	glass_shape_init(&shape, (float)power_view.menu_x, (float)power_view.menu_y, (float)POWER_MENU_WIDTH, (float)power_view.menu_height);
	shape.mode = MODE_GLASS;
	shape.radius = POWER_MENU_RADIUS;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.86f;
	shape.edge = 0.85f;
	glass_shape_draw(server, command, &shape);

	over = power_row_at(server->pointer_x, server->pointer_y);
	for (index = 0U; index < power_view.row_count; index++) {
		const struct power_row *row = &power_view.rows[index];
		int32_t top = power_view.menu_y + row->y;
		int32_t baseline = top + row->height / 2 + 5;

		if (row->kind == POWER_ROW_SEPARATOR) {
			glass_draw_solid(server, command, (float)(power_view.menu_x + 12), (float)(top + row->height / 2), (float)(POWER_MENU_WIDTH - 24), 1.0f, 0.0f, line);
			continue;
		}
		if (row->kind == POWER_ROW_TITLE) {
			glass_draw_text(server, command, SIZE_BAR, power_view.menu_x + 14, baseline, row->label, POWER_MENU_WIDTH - 28, soft);
			continue;
		}
		kwl_hover_probe(server, power_view.menu_x, top, POWER_MENU_WIDTH, row->height);
		if (over == row) {
			float fill[4];
			kwl_accent_colour(server, 0U, KWL_ACCENT_FILL, 0.20f, fill);
			glass_draw_solid(server, command, (float)(power_view.menu_x + 6), (float)top, (float)(POWER_MENU_WIDTH - 12), (float)row->height, POWER_ROW_LIT_RADIUS, fill);
		}
		if (row->strategy == power_view.current_strategy) {
			float accent[4];
			int32_t middle = top + row->height / 2;
			unsigned kept;
			kwl_accent_colour(server, 0U, KWL_ACCENT_FILL, 1.0f, accent);
			kept = kwl_accent_as_is(server);
			if (glass_glyph_advance(server, SIZE_BAR, GLASS_CHECK_GLYPH) > 0)
				glass_draw_glyph(server, command, SIZE_BAR, GLASS_CHECK_GLYPH, power_view.menu_x + 14, baseline, accent);
			else
				glass_draw_solid(server, command, (float)(power_view.menu_x + 15), (float)(middle - 4), 8.0f, 8.0f, 2.0f, accent);
			kwl_accent_done(server, kept);
		}
		glass_draw_text(server, command, SIZE_TITLE, power_view.menu_x + 34, baseline, row->label, POWER_MENU_WIDTH - 48, dark);
	}
}

int
kwl_power_menu_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	const struct power_row *row;

	if (!power_view.open)
		return 0;
	if (state == 0U)
		return 1;
	if (server->pointer_x < power_view.menu_x ||
	    server->pointer_x >= power_view.menu_x + POWER_MENU_WIDTH ||
	    server->pointer_y < power_view.menu_y ||
	    server->pointer_y >= power_view.menu_y + power_view.menu_height) {
		kwl_power_menu_dismiss(server, "outside");
		return 1;
	}
	row = power_row_at(server->pointer_x, server->pointer_y);
	if (row != NULL && button == KWL_BUTTON_LEFT) {
		power_choose(server, row->strategy);
		kwl_power_menu_dismiss(server, "select");
	}
	return 1;
}

int
kwl_power_menu_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	if (!power_view.open)
		return 0;
	if (key == POWER_KEY_ESC && state != 0U) {
		kwl_power_menu_dismiss(server, "key");
		kwl_bar_popups_esc_suppress();
	}
	return 1;
}

int
kwl_power_menu_motion(
	struct kwl_server *server)
{
	const struct power_row *over;
	int32_t y;

	if (!power_view.open)
		return 0;
	over = power_row_at(server->pointer_x, server->pointer_y);
	y = (over != NULL) ? over->y : -1;
	if (y != power_view.hover_y) {
		power_view.hover_y = y;
		server->dirty = 1;
	}
	return 1;
}

/* Gives a mode's name on the screen. */
static const char *
power_mode_label(
	uint32_t strategy)
{
	/* Each mode; one the system does not name reads as the middle one. */
	switch (strategy) {
	case KL_BACKEND_POWER_STRATEGY_POWERSAVE:
		return kl_tr("Power Saving");
	case KL_BACKEND_POWER_STRATEGY_PERFORMANCE:
		return kl_tr("Performance");
	case KL_BACKEND_POWER_STRATEGY_BALANCED:
	default:
		return kl_tr("Balanced");
	}
}

/* Keeps a chosen mode as the preference of the power source in use, and sets and saves it. */
static void
power_choose(
	struct kwl_server *server,
	uint32_t strategy)
{
	/* AC has its own preference; every other source is the battery's. */
	if (server->power.source == KL_BACKEND_POWER_SOURCE_AC)
		power_view.ac_strategy = strategy;
	else
		power_view.battery_strategy = strategy;

	/* Set, and written to the preferences. */
	power_io_dispatch(server, POWER_JOB_SET, strategy, 1);
}

/* Gives the page's title. */
static const char *
power_page_title(void)
{
	/* Succeeded: the subject's name. */
	return kl_tr("Power Mode");
}

/* Lists the places of a pane that take a press: the modes, while one can be chosen. */
static void
power_page_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	size_t start[POWER_PAGE_LINES];
	size_t length[POWER_PAGE_LINES];
	unsigned lines;
	unsigned index;
	int32_t top;

	/* The left pane: the battery's picture and words, or one line without a battery. */
	if (pane == 0U) {
		list->height = POWER_PAGE_BATTERY;
		if (server->power.percent < 0)
			list->height = KWL_STATUS_ROW;
		return;
	}

	/* A system whose mode cannot be changed has only the words saying so. */
	if (power_view.unsupported) {
		lines = power_page_wrap(server, width, start, length);
		list->height = (int32_t)lines * POWER_PAGE_LINE;
		return;
	}

	/* A heading, then a row for each mode. */
	top = KWL_STATUS_HEADING;
	for (index = 0U; index < POWER_MODES; index++) {
		(void)kwl_status_list_add(list, POWER_PAGE_CHOOSE, power_modes[index], "mode", 0, top, width, KWL_STATUS_ROW);
		top += KWL_STATUS_ROW;
	}
	list->height = top;
}

/* Draws a pane of the page. */
static void
power_page_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	UNUSED_PARAMETER(list);

	/* The battery at the left, the modes at the right. */
	if (pane == 0U) {
		power_page_draw_battery(server, command, area);
		return;
	}
	power_page_draw_modes(server, command, area);
}

/* Draws the left pane: the battery's picture, its charge and its state; without a battery only that the machine is plugged in. */
static void
power_page_draw_battery(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area)
{
	const char *state;
	char percent[16];
	float accent[4];
	unsigned plugged;
	unsigned kept;
	int32_t x;
	int32_t width;

	/* The words stand in from the card's edge. */
	x = area->x + POWER_PAGE_INSET;
	width = area->width - 2 * POWER_PAGE_INSET;

	/* A machine without a battery says only that it is plugged in, and only when it is known to be. */
	if (server->power.percent < 0) {
		if (server->power.source == KL_BACKEND_POWER_SOURCE_AC)
			glass_draw_text(server, command, SIZE_BAR, x, area->y + KWL_STATUS_ROW / 2 + 5, kl_tr("Plugged in"), width, kwl_status_soft);
		return;
	}

	/* The picture, in the accent that reads on the card. */
	plugged = kwl_shell_battery_plugged(server);
	kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, 1.0f, accent);
	kept = kwl_accent_as_is(server);
	glass_draw_battery(server, command, x, area->y + POWER_PAGE_PICTURE, server->power.percent, plugged, accent);
	kwl_accent_done(server, kept);

	/* The charge. */
	(void)snprintf(percent, sizeof(percent), "%d%%", server->power.percent);
	glass_draw_text(server, command, SIZE_TITLE, x, area->y + POWER_PAGE_CHARGE, percent, width, kwl_status_ink);

	/* Charging, on the adapter, or else (an unknown source too) on the battery. */
	state = kl_tr("On battery");
	if (server->power.charging != 0U)
		state = kl_tr("Charging");
	else if (server->power.source == KL_BACKEND_POWER_SOURCE_AC)
		state = kl_tr("Plugged in");
	glass_draw_text(server, command, SIZE_BAR, x, area->y + POWER_PAGE_STATE, state, width, kwl_status_soft);
}

/* Draws the right pane: the modes with the one in force chosen, or that the mode cannot be changed. */
static void
power_page_draw_modes(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area)
{
	const char *words;
	struct kwl_status_row shown;
	struct kwl_status_rect rect;
	size_t start[POWER_PAGE_LINES];
	size_t length[POWER_PAGE_LINES];
	char line[160];
	unsigned lines;
	unsigned index;
	int32_t baseline;

	/* Nothing to choose: the words alone, a line at a time. */
	if (power_view.unsupported) {
		words = kl_tr("This mode cannot be changed.");
		lines = power_page_wrap(server, area->width, start, length);
		for (index = 0U; index < lines; index++) {
			(void)snprintf(line, sizeof(line), "%.*s", (int)length[index], words + start[index]);
			baseline = area->y + (int32_t)index * POWER_PAGE_LINE + POWER_PAGE_LINE / 2 + 5;
			glass_draw_text(server, command, SIZE_BAR, area->x + POWER_PAGE_INSET, baseline, line, area->width - 2 * POWER_PAGE_INSET, kwl_status_soft);
		}
		return;
	}

	/* The heading, then the modes. */
	kwl_status_draw_heading(server, command, area, 0, kl_tr("Power Mode"));
	rect.x = 0;
	rect.width = area->width;
	rect.height = KWL_STATUS_ROW;
	for (index = 0U; index < POWER_MODES; index++) {
		memset(&shown, 0, sizeof(shown));
		shown.icon = GLASS_ICON_COUNT;
		shown.name = power_mode_label(power_modes[index]);
		shown.mark = GLASS_ICON_COUNT;
		if (power_modes[index] == power_view.current_strategy)
			shown.chosen = 1U;
		rect.y = KWL_STATUS_HEADING + (int32_t)index * KWL_STATUS_ROW;
		kwl_status_draw_row(server, command, area, &rect, &shown);
	}
}

/* Breaks the words of a mode that cannot be changed into the lines of a pane of a width; returns how many. */
static unsigned
power_page_wrap(
	struct kwl_server *server,
	int32_t width,
	size_t *start,
	size_t *length)
{
	unsigned lines;

	/* Within the words' inset on both sides. */
	lines = kwl_text_wrap(server, SIZE_BAR, kl_tr("This mode cannot be changed."), width - 2 * POWER_PAGE_INSET, POWER_PAGE_LINES, start, length);
	return lines;
}

/* Takes a press on a mode: chosen, the popup staying open. */
static void
power_page_act(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x)
{
	UNUSED_PARAMETER(x);

	/* The place's number is the mode. */
	power_choose(server, item->index);
}

/* The page comes: the preferences read and the strategy in force asked for. */
static void
power_page_opened(
	struct kwl_server *server)
{
	power_conf_load();
	power_io_dispatch(server, POWER_JOB_GET, 0U, 0);
}

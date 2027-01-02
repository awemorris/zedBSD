/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cloud Storage bar indicator and status panel backing.
 *
 * Shown on the status bar only while the session is unlocked, at least one
 * readable online account enables Storage, and the cloudsync executable is
 * installed.  The status watcher is opened lazily only after those conditions
 * become true so systems without cloudsync open no watcher or socket.
 */

#include "kwl.h"
#include "glass.h"
#include "icons.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland_online_account.h>
#include <keiland/keiland_tr.h>

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Default sync daemon executable checked before showing the cloud icon. */
#define ONLINE_CLOUD_PROGRAM	KEILAND_LIBEXECDIR "/cloudsync"

/* Optimistic hold window for switch toggles, and busy icon hysteresis. */
#define ONLINE_SWITCH_HOLD_MS	4000ULL
#define ONLINE_BUSY_DELAY_MS	2000ULL
#define ONLINE_BUSY_LINGER_MS	1000ULL

/*
 * What the icon and the status panel's row show: kept from one tick to the
 * next, so the frame is drawn again only when one of them changes.
 */
struct online_bar_view {
	unsigned icon;
	unsigned pale;
	unsigned usable;
	unsigned on;
	unsigned alert;
	char text[160];
};

/* Module-wide Cloud Storage status icon and switch state. */
static struct {
	const char *program;
	struct kl_backend_online_status_watch *watch;
	unsigned watch_tried;
	struct kl_backend_online_status status;
	/* The last status with something busy: the row's words say this work, also for the moment after it ends. */
	struct kl_backend_online_status shown;
	/* What was shown at the last tick. */
	struct online_bar_view drawn;
	unsigned switch_pending;
	unsigned switch_wanted;
	uint64_t switch_until;
	unsigned shown_busy;
	unsigned busy_waiting;
	unsigned busy_lingering;
	uint64_t busy_since;
	uint64_t busy_linger_until;
	struct kwl_plane_places icons;
	int32_t icon_width;
	int last_shown;
	struct kwl_timer wake_timer;
	unsigned timer_armed;
} online_bar_state;

static const char *online_bar_program(void);
static int online_bar_has_program(void);
static unsigned online_bar_actual_on(const struct kl_backend_online_status *status);
static unsigned online_bar_switch_on(uint64_t now);
static void online_bar_step_busy(uint64_t now, int *dirty);
static void online_bar_arm_timer(struct kwl_server *server);
static unsigned online_bar_icon(unsigned switch_on, unsigned *pale);
static void online_bar_view(struct online_bar_view *view);
static void online_bar_words(unsigned brief, unsigned *alert, char *text, size_t size);
static int online_bar_trouble_words(unsigned *alert, char *text, size_t size);
static void online_bar_work_words(unsigned brief, char *text, size_t size);

/*
 * Overrides the cloudsync executable path checked by the bar indicator,
 * resetting cached watcher state for host tests.
 */
void
kwl_online_bar_set_program(
	const char *path)
{
	/* Tears down any previous watcher so the new path starts cleanly. */
	kwl_online_bar_close();
	online_bar_state.program = path;
}

/*
 * Tells whether the bar shows the Cloud Storage icon now (1) or hides it (0).
 *
 * Hidden on the greeter, while locked, without any Storage account, or when
 * the cloudsync executable is not present.
 */
int
kwl_online_bar_width(
	struct kwl_server *server)
{
	int has_storage;
	int has_program;

	if (server == NULL || server->greeter != 0U || server->locked != 0U)
		return 0;

	has_storage = kwl_online_daemons_has_use(KL_ONLINE_USE_STORAGE);
	if (has_storage == 0)
		return 0;

	has_program = online_bar_has_program();
	if (has_program == 0)
		return 0;

	/* Succeeded: a single standard icon slot is shown. */
	return 1;
}

/*
 * Polls backend online status updates, settles optimistic switch holds,
 * and drives the 2-second start / 1-second linger busy icon hysteresis.
 */
void
kwl_online_bar_tick(
	struct kwl_server *server)
{
	struct online_bar_view view;
	uint64_t now;
	unsigned changed;
	int dirty;
	int shown;
	int compared;
	int pause_error;
	int error;

	if (server == NULL)
		return;

	now = kwl_milliseconds();
	dirty = 0;

	/* Open the backend status watcher only when Cloud Storage is configured and installed. */
	if (server->greeter == 0U &&
	    online_bar_state.watch == NULL &&
	    online_bar_state.watch_tried == 0U &&
	    kwl_online_daemons_has_use(KL_ONLINE_USE_STORAGE) != 0 &&
	    online_bar_has_program() != 0) {
		online_bar_state.watch_tried = 1U;
		online_bar_state.watch = kl_backend_online_status_open();
	}

	/* Collect arrived daemon snapshots and PAUSE/RESUME command replies. */
	if (online_bar_state.watch != NULL) {
		changed = 0U;
		error = kl_backend_online_status_update(online_bar_state.watch, &changed);
		if (error == 0 && (changed & KL_BACKEND_ONLINE_CHANGED_STATUS) != 0U) {
			(void)kl_backend_online_status_get(online_bar_state.watch, KL_BACKEND_ONLINE_CLOUD, &online_bar_state.status);
			if (online_bar_state.switch_pending != 0U &&
			    online_bar_actual_on(&online_bar_state.status) == online_bar_state.switch_wanted) {
				online_bar_state.switch_pending = 0U;
				online_bar_state.switch_until = 0ULL;
			}
		}

		/* The popup takes the lists and the answers. */
		if (error == 0 && changed != 0U)
			kwl_cloud_bar_changed(server, changed);

		while (kl_backend_online_status_take_pause(online_bar_state.watch, &pause_error) != 0) {
			if (pause_error != 0) {
				online_bar_state.switch_pending = 0U;
				online_bar_state.switch_until = 0ULL;
				dirty = 1;
				printf("KWL ONLINE pause error=%d\n", pause_error);
			} else if (online_bar_actual_on(&online_bar_state.status) == online_bar_state.switch_wanted) {
				online_bar_state.switch_pending = 0U;
				online_bar_state.switch_until = 0ULL;
				dirty = 1;
			}
		}
	}

	/* Expire optimistic switch hold if the daemon never confirmed within the window. */
	if (online_bar_state.switch_pending != 0U && now >= online_bar_state.switch_until) {
		online_bar_state.switch_pending = 0U;
		online_bar_state.switch_until = 0ULL;
		dirty = 1;
	}

	/* Keeps the work to say: while something is busy it is the latest, and it stays once it ends. */
	if (online_bar_state.status.busy != 0U)
		online_bar_state.shown = online_bar_state.status;

	online_bar_step_busy(now, &dirty);
	online_bar_arm_timer(server);

	shown = kwl_online_bar_width(server);
	if (shown != online_bar_state.last_shown) {
		online_bar_state.last_shown = shown;
		dirty = 1;
	}

	/* A STATUS that leaves the icon and the row as they were draws nothing. */
	online_bar_view(&view);
	compared = memcmp(&view, &online_bar_state.drawn, sizeof(view));
	if (compared != 0) {
		online_bar_state.drawn = view;
		dirty = 1;
	}

	if (dirty != 0)
		server->dirty = 1;
}

/*
 * Draws the Cloud Storage icon in its 20-pixel square at x on the active
 * output's bar and records its place, which the popup lines up under.
 */
void
kwl_online_bar_draw_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t top,
	const float *ink)
{
	float colour[4];
	float accent[4];
	int32_t middle;
	unsigned icon;
	unsigned pale;
	unsigned switch_on;
	int shown;

	shown = kwl_online_bar_width(server);
	if (shown == 0)
		return;

	kwl_plane_place(&online_bar_state.icons, server->view_output, x - 5, top);
	online_bar_state.icon_width = 30;

	middle = top + KWL_GLASS_BAR_MIDDLE;
	memcpy(colour, ink, sizeof(colour));

	/* While the popup is open, a pale back of the accent behind the icon it hangs from. */
	if (kwl_cloud_open_output() == server->view_output) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.28f, accent);
		glass_draw_solid(server, command, (float)(x - 5), (float)(middle - 14), (float)online_bar_state.icon_width, 28.0f, 7.0f, accent);
	}

	/* The cloud that tells the state, faded when nothing can be synced. */
	switch_on = online_bar_switch_on(kwl_milliseconds());
	icon = online_bar_icon(switch_on, &pale);
	if (pale != 0U)
		colour[3] *= 0.35f;

	glass_draw_icon(server, command, icon, x, middle - 10, 20U, colour);
}

/*
 * Fills the Cloud Storage row for the 1st-level status panel: whether the
 * switch is usable, its ON/OFF position, whether the status text should be
 * drawn in the red warning color, and the 1-line status string.
 */
void
kwl_online_bar_panel_state(
	unsigned *usable,
	unsigned *on,
	unsigned *alert,
	char *text,
	size_t size)
{
	const struct kl_backend_online_status *status;
	unsigned switch_on;

	status = &online_bar_state.status;
	switch_on = online_bar_switch_on(kwl_milliseconds());

	/* The switch works once the daemon runs and has an account. */
	if (usable != NULL) {
		*usable = 0U;
		if (status->running != 0U && status->accounts > 0U)
			*usable = 1U;
	}

	if (on != NULL)
		*on = switch_on;
	if (alert != NULL)
		*alert = 0U;

	/* A caller may want the switch alone. */
	if (text == NULL || size == 0U)
		return;

	/* Writes the row's words, and marks them when they are a warning. */
	online_bar_words(0U, alert, text, size);
}

/* Gives the row's shorter words for a narrow row, empty when the words it says now have none. */
void
kwl_online_bar_panel_brief(
	char *text,
	size_t size)
{
	/* A buffer of no length takes nothing. */
	if (text == NULL || size == 0U)
		return;

	online_bar_words(1U, NULL, text, size);
}

/* Tells whether the sync has gone on long enough to be shown (1) or not (0). */
unsigned
kwl_online_bar_shown_busy(
	void)
{
	/* The same 2 seconds of patience and 1 second of rest as the icon's. */
	return online_bar_state.shown_busy;
}

/*
 * Toggles Cloud Storage PAUSE/RESUME from the status panel switch, holding the
 * requested switch position optimistically until the daemon confirms or errs.
 */
void
kwl_online_bar_panel_switch(
	struct kwl_server *server)
{
	unsigned usable;
	unsigned on;
	unsigned alert;
	unsigned wanted_on;
	unsigned paused;
	int error;

	kwl_online_bar_panel_state(&usable, &on, &alert, NULL, 0U);
	if (usable == 0U || online_bar_state.watch == NULL)
		return;

	wanted_on = on == 0U ? 1U : 0U;
	paused = wanted_on == 0U ? 1U : 0U;
	error = kl_backend_online_status_pause(online_bar_state.watch, paused);
	printf("KWL ONLINE switch on=%u error=%d\n", wanted_on, error);
	if (error == 0) {
		online_bar_state.switch_pending = 1U;
		online_bar_state.switch_wanted = wanted_on;
		online_bar_state.switch_until = kwl_milliseconds() + ONLINE_SWITCH_HOLD_MS;
		online_bar_arm_timer(server);
	}

	if (server != NULL)
		server->dirty = 1;
}

/*
 * Opens the second level of Cloud Storage on an output's bar when the user
 * activates the Cloud Storage row of the status panel.
 */
void
kwl_online_bar_panel_open(
	struct kwl_server *server,
	unsigned slot)
{
	kwl_cloud_open(server, slot);
}

/*
 * Closes the backend status watcher and clears cached indicator state on
 * compositor shutdown.
 */
void
kwl_online_bar_close(
	void)
{
	const char *saved_program;

	if (online_bar_state.watch != NULL)
		kl_backend_online_status_close(online_bar_state.watch);

	saved_program = online_bar_state.program;
	memset(&online_bar_state, 0, sizeof(online_bar_state));
	online_bar_state.program = saved_program;
}

/* Gives the watcher of the cloud daemon, NULL while there is no cloud storage. */
struct kl_backend_online_status_watch *
kwl_online_bar_watch(
	void)
{
	return online_bar_state.watch;
}

/* Gives where the icon was last drawn on an output's bar.  Returns 0 when it was not. */
int
kwl_online_bar_icon_place(
	unsigned slot,
	int32_t *x,
	int32_t *top,
	int32_t *width)
{
	int placed;

	placed = kwl_plane_placed(&online_bar_state.icons, slot, x, top);
	if (placed == 0)
		return 0;
	*width = online_bar_state.icon_width;

	/* Succeeded: the icon's place. */
	return 1;
}

/* Returns the configured cloudsync executable path. */
static const char *
online_bar_program(
	void)
{
	if (online_bar_state.program != NULL)
		return online_bar_state.program;

	return ONLINE_CLOUD_PROGRAM;
}

/* Checks whether the configured cloudsync executable is runnable. */
static int
online_bar_has_program(
	void)
{
	const char *program;

	program = online_bar_program();
	if (program == NULL || program[0] == '\0')
		return 0;

	if (access(program, X_OK) != 0)
		return 0;

	return 1;
}

/* Translates summarized daemon status into actual ON (1) or OFF (0). */
static unsigned
online_bar_actual_on(
	const struct kl_backend_online_status *status)
{
	if (status->accounts > 0U && status->paused != 0U)
		return 0U;

	return 1U;
}

/* Computes effective switch state including active optimistic toggle holds. */
static unsigned
online_bar_switch_on(
	uint64_t now)
{
	unsigned actual;

	actual = online_bar_actual_on(&online_bar_state.status);
	if (online_bar_state.switch_pending != 0U && now < online_bar_state.switch_until)
		return online_bar_state.switch_wanted;

	return actual;
}

/* Chooses the bar's cloud, and whether it is faded. */
static unsigned
online_bar_icon(
	unsigned switch_on,
	unsigned *pale)
{
	const struct kl_backend_online_status *status;

	status = &online_bar_state.status;
	*pale = 0U;

	/* Off, or no daemon: a faded cloud. */
	if (switch_on == 0U || status->running == 0U) {
		*pale = 1U;
		return GLASS_ICON_CLOUD;
	}

	/* What the user can mend comes before any progress. */
	if (status->blocked > 0U || status->attention > 0U)
		return GLASS_ICON_CLOUD_ALERT;

	/* With every account offline nothing moves. */
	if (status->accounts > 0U && status->offline >= status->accounts) {
		*pale = 1U;
		return GLASS_ICON_CLOUD;
	}

	/* A sync that has gone on long enough. */
	if (online_bar_state.shown_busy != 0U)
		return GLASS_ICON_CLOUD_SYNC;

	/* Succeeded: the plain cloud. */
	return GLASS_ICON_CLOUD;
}

/* Gathers what the icon and the row show now. */
static void
online_bar_view(
	struct online_bar_view *view)
{
	unsigned switch_on;

	/* Cleared as a whole, so two views compare byte for byte. */
	memset(view, 0, sizeof(*view));

	/* The icon and its shade. */
	switch_on = online_bar_switch_on(kwl_milliseconds());
	view->icon = online_bar_icon(switch_on, &view->pale);

	/* The row's switch, colour and words. */
	kwl_online_bar_panel_state(&view->usable, &view->on, &view->alert, view->text, sizeof(view->text));
}

/*
 * Writes the row's words, the first of these that holds: a trouble, the work
 * under way once it has gone on long enough, no answer of the service, an
 * account that prepares, and that all is synced.  brief asks for the shorter
 * form, which only the work under way has; text is left empty for the rest.
 */
static void
online_bar_words(
	unsigned brief,
	unsigned *alert,
	char *text,
	size_t size)
{
	const struct kl_backend_online_status *status;
	int said;

	status = &online_bar_state.status;

	/* A trouble, or a sync that cannot run, is said before any progress. */
	said = online_bar_trouble_words(alert, text, size);
	if (said != 0) {
		if (brief != 0U)
			text[0] = '\0';
		return;
	}

	/* The work under way, not before it has gone on for the 2 seconds. */
	if (online_bar_state.shown_busy != 0U) {
		online_bar_work_words(brief, text, size);
		return;
	}

	/* The rest has no shorter form. */
	text[0] = '\0';
	if (brief != 0U)
		return;

	/* The service gave some account no answer. */
	if (status->retrying > 0U) {
		(void)snprintf(text, size, "%s", kl_tr("Trying again"));
		return;
	}

	/* An account has not finished its first round. */
	if (status->preparing > 0U) {
		(void)snprintf(text, size, "%s", kl_tr("Getting ready"));
		return;
	}

	(void)snprintf(text, size, "%s", kl_tr("Up to date"));
}

/*
 * Writes the words of a sync that does not run, is off, has something the
 * user can mend, or is offline.  Returns 0 and writes nothing otherwise.
 */
static int
online_bar_trouble_words(
	unsigned *alert,
	char *text,
	size_t size)
{
	const struct kl_backend_online_status *status;
	char number[32];
	unsigned switch_on;

	status = &online_bar_state.status;
	switch_on = online_bar_switch_on(kwl_milliseconds());

	/* No daemon to sync. */
	if (status->running == 0U) {
		(void)snprintf(text, size, "%s", kl_tr("Sync is not running"));
		return 1;
	}

	/* The user's switch is off; what waits for it is counted. */
	if (switch_on == 0U) {
		if (status->pending > 0U) {
			(void)snprintf(number, sizeof(number), "%u", status->pending);
			(void)kl_tr_format(text, size, kl_tr("Off - {1} changes waiting"), number, (const char *)NULL);
		} else {
			(void)snprintf(text, size, "%s", kl_tr("Off"));
		}

		return 1;
	}

	/* Changes that cannot be synced, in the warning colour. */
	if (status->blocked > 0U) {
		if (alert != NULL)
			*alert = 1U;
		(void)snprintf(number, sizeof(number), "%u", status->blocked);
		(void)kl_tr_format(text, size, kl_tr("{1} items could not be synced"), number, (const char *)NULL);
		return 1;
	}

	/* An account that waits for the user, in the warning colour. */
	if (status->attention > 0U) {
		if (alert != NULL)
			*alert = 1U;
		if (status->sign_in > 0U) {
			(void)snprintf(text, size, "%s", kl_tr("Sign in again"));
		} else if (status->full > 0U) {
			(void)snprintf(text, size, "%s", kl_tr("The cloud storage is full"));
		} else {
			(void)snprintf(text, size, "%s", kl_tr("Needs your attention"));
		}

		return 1;
	}

	/* Every account is offline. */
	if (status->accounts > 0U && status->offline >= status->accounts) {
		(void)snprintf(text, size, "%s", kl_tr("Offline"));
		return 1;
	}

	/* Succeeded: nothing of that kind is to be said. */
	return 0;
}

/* Writes the words of the work under way: a list first, then the files sent and fetched, else a check. */
static void
online_bar_work_words(
	unsigned brief,
	char *text,
	size_t size)
{
	const struct kl_backend_online_work *work;
	unsigned way;

	work = &online_bar_state.shown.work;

	/* A list of the service, with or without files moving beside it. */
	if (work->listing != 0U) {
		if (brief != 0U) {
			(void)snprintf(text, size, "%s", kl_tr("Listing items"));
		} else {
			kwl_cloud_list_words(work, 1U, text, size);
		}

		return;
	}

	/* A check that moves no file has only the one form. */
	if (work->up_all <= 0 && work->down_all <= 0) {
		text[0] = '\0';
		if (brief == 0U)
			(void)snprintf(text, size, "%s", kl_tr("Syncing..."));
		return;
	}

	/* Files sent, fetched, or both. */
	way = KWL_CLOUD_WAY_BOTH;
	if (work->down_all <= 0) {
		way = KWL_CLOUD_WAY_UP;
	} else if (work->up_all <= 0) {
		way = KWL_CLOUD_WAY_DOWN;
	}

	kwl_cloud_way_words(work, way, brief, text, size);
}

/* Applies 2-second start and 1-second linger hysteresis to the busy icon state. */
static void
online_bar_step_busy(
	uint64_t now,
	int *dirty)
{
	unsigned switch_on;
	int raw_busy;

	switch_on = online_bar_switch_on(now);
	if (online_bar_state.status.running == 0U || switch_on == 0U) {
		if (online_bar_state.shown_busy != 0U)
			*dirty = 1;
		online_bar_state.shown_busy = 0U;
		online_bar_state.busy_waiting = 0U;
		online_bar_state.busy_lingering = 0U;
		return;
	}

	raw_busy = online_bar_state.status.busy != 0U;
	if (raw_busy != 0) {
		online_bar_state.busy_lingering = 0U;
		if (online_bar_state.shown_busy == 0U) {
			if (online_bar_state.busy_waiting == 0U) {
				online_bar_state.busy_waiting = 1U;
				online_bar_state.busy_since = now;
			}

			if (now >= online_bar_state.busy_since + ONLINE_BUSY_DELAY_MS) {
				online_bar_state.shown_busy = 1U;
				online_bar_state.busy_waiting = 0U;
				*dirty = 1;
			}
		}

		return;
	}

	online_bar_state.busy_waiting = 0U;
	if (online_bar_state.shown_busy != 0U) {
		if (online_bar_state.busy_lingering == 0U) {
			online_bar_state.busy_lingering = 1U;
			online_bar_state.busy_linger_until = now + ONLINE_BUSY_LINGER_MS;
		} else if (now >= online_bar_state.busy_linger_until) {
			online_bar_state.shown_busy = 0U;
			online_bar_state.busy_lingering = 0U;
			*dirty = 1;
		}
	}
}

/* Arms or disarms the wake timer for pending switch-hold or busy deadlines. */
static void
online_bar_arm_timer(
	struct kwl_server *server)
{
	uint64_t earliest;

	if (server == NULL)
		return;

	earliest = UINT64_MAX;
	if (online_bar_state.busy_waiting != 0U &&
	    online_bar_state.busy_since + ONLINE_BUSY_DELAY_MS < earliest)
		earliest = online_bar_state.busy_since + ONLINE_BUSY_DELAY_MS;
	if (online_bar_state.busy_lingering != 0U &&
	    online_bar_state.busy_linger_until < earliest)
		earliest = online_bar_state.busy_linger_until;
	if (online_bar_state.switch_pending != 0U &&
	    online_bar_state.switch_until < earliest)
		earliest = online_bar_state.switch_until;

	if (earliest < UINT64_MAX) {
		kwl_timer_wake_at(server, &online_bar_state.wake_timer, "online-bar", earliest);
		online_bar_state.timer_armed = 1U;
	} else if (online_bar_state.timer_armed != 0U) {
		kwl_timer_wake_at(server, &online_bar_state.wake_timer, "online-bar", UINT64_MAX);
		online_bar_state.timer_armed = 0U;
	}
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The network in the glass look's system bar: an icon beside the battery
 * that shows how the machine is connected, and the Wi-Fi page of the system
 * indicator's popup (status-panel.c).
 *
 * The icon is the Wi-Fi's fan (lit as far as the signal is strong when
 * connected, pale while searching or joining, pale and struck through when
 * the Wi-Fi is off) and a small tree of three boxes for a wired connection.
 * With no connection at all it is a pale fan.
 *
 * The Wi-Fi page has the network in use with its details and the wired line
 * at the left, the other networks at the right, and the key field under the
 * one a key is asked for.  A press on a network joins it with its saved
 * profile; a network that asks for a key and has none saved opens the key
 * field, and Enter saves the key in the user's store, tells the daemon and
 * joins, done by the system extension's thread (system.c).  The head's
 * switch turns the Wi-Fi on or off.  While the page shows, the radios are
 * kept scanning: the page is one of the holders the compositor counts with
 * the system extension's network objects that asked for scans, and while
 * any holder is there libkeiland-backend asks the daemon for fresh scans.
 * The field takes the keys (also the on-screen keyboard's, before any
 * window), and the typed key is wiped whenever the field or the page goes,
 * by whatever way.
 *
 * From the press on a network until its join is answered, the page says
 * "Connecting to X..." (switching networks takes about ten seconds).
 *
 * libkeiland-backend carries one request at a time.  A switch or a network
 * pressed while another request (a Settings window's, say) is still out
 * waits in one slot and is sent when that one is answered, rather than
 * being refused with "busy".
 *
 * All of it comes through libkeiland-backend (kl_backend_network_*): the compositor never
 * speaks networkd's protocol.  Nothing here waits for the daemon; each tick
 * reads what has arrived.
 *
 * The watch is shared with Keiland's system extension (system.c): each tick
 * tells it the new state and scan, and hands it the answer of a request it
 * sent; the slot is still sent after that answer.
 *
 * The details under the network in use (the interface, its IPv4 address and
 * mask, the DNS servers, its hardware address and MTU, the Wi-Fi's signal
 * and the bytes received and sent with their rates, network-info.c) are read
 * on the system extension's thread (the details reading, system.c), when the
 * page comes and again each NETWORK_INFO_REFRESH_MS while it shows.
 */

#include "glass.h"
#include "notify.h"
#include "status-page.h"
#include "text-wrap.h"
#include "userland/desktop/wayland/network-info.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* A parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The evdev codes of Esc, Backspace, Enter, the keypad's Enter and N. */
#define NETWORK_KEY_ESC		1U
#define NETWORK_KEY_BACKSPACE	14U
#define NETWORK_KEY_ENTER	28U
#define NETWORK_KEY_KPENTER	96U
#define NETWORK_KEY_N		49U

/* The state of a key that repeats while it is held. */
#define NETWORK_KEY_REPEATED	2U

/* How many evdev codes the character tables cover (up to the space bar). */
#define NETWORK_KEYS		58U

/* How long the switch keeps the position asked after a successful answer, for the state to agree (BUG-183). */
#define NETWORK_SWITCH_HOLD_MS	4000U

/* How long after the desktop starts a daemon not heard from yet is waited for rather than called missing (BUG-176). */
#define NETWORK_START_GRACE_MS	30000U

/* The depressed Shift and the locked Caps Lock in the seat's modifier masks. */
#define NETWORK_SHIFT		0x1U
#define NETWORK_CAPS		0x2U

/* The depressed Super in the seat's modifier mask: Super+N is the popup's, not the key field's. */
#define NETWORK_SUPER		0x40U

/* The shortest and the longest WPA passphrase, in characters. */
#define NETWORK_KEY_MIN		8U
#define NETWORK_KEY_MAX		63U

/* The most bytes of the mask drawn for a character of the key. */
#define NETWORK_MASK_MAX	3U

/* How often the details are read again while the page shows. */
#define NETWORK_INFO_REFRESH_MS		1000U

/* The most rows a pane of the page has: the networks, and the other lines beside them. */
#define NETWORK_ROWS_MAX	(KL_BACKEND_NETWORK_SCAN_MAX + 16)

/* The lines a failure takes at most. */
#define NETWORK_FAILURE_LINES	3

/*
 * The Wi-Fi page's measures: the left's icon, name, text line, gap, button
 * and detail rows; the right's network, note and key field rows; how many
 * lines the left's state takes at most, where a detail's value starts at
 * the leftmost, and how far the words stand from a pane's sides.
 */
#define NETWORK_PAGE_ICON	30
#define NETWORK_PAGE_NAME	26
#define NETWORK_PAGE_LINE	22
#define NETWORK_PAGE_GAP	8
#define NETWORK_PAGE_BUTTON	30
#define NETWORK_PAGE_DETAIL	24
#define NETWORK_PAGE_ROW	36
#define NETWORK_PAGE_NOTE	28
#define NETWORK_PAGE_KEY	36
#define NETWORK_PAGE_STATE_LINES	2
#define NETWORK_PAGE_LABEL	96
#define NETWORK_PAGE_INSET	10

/* What a press on a place of the Wi-Fi page does. */
#define NETWORK_PAGE_DISCONNECT	1U
#define NETWORK_PAGE_JOIN	2U

/* The kinds of row. */
enum network_row_kind {
	NETWORK_ROW_NOTE,
	NETWORK_ROW_SEPARATOR,
	NETWORK_ROW_AP,
	NETWORK_ROW_WIRED,
	NETWORK_ROW_KEY,
	NETWORK_ROW_ICON,
	NETWORK_ROW_SSID,
	NETWORK_ROW_BUTTON,
	NETWORK_ROW_DETAIL,
	NETWORK_ROW_HEADING,
	NETWORK_ROW_ALERT
};

/*
 * One row of a pane of the Wi-Fi page: what it is, its text, its place
 * (from the pane's top), and for a network
 * the scan's entry it shows (for a detail, its row of info_rows).
 */
struct network_row {
	enum network_row_kind kind;
	char text[160];
	int32_t y;
	int32_t height;
	unsigned ap;
};

/*
 * The network's side of the system bar: the watch libkeiland-backend keeps
 * (NULL until the first tick of the desktop, and while it cannot be made),
 * the state and scan last read from it, the page's rows, where the icon was
 * last drawn on each output's bar (the system bar's and each head's) and
 * its size (logged once), the network last asked to be joined, and the text
 * of the last failed request.
 *
 * The key field: key_open while it is shown, for key_ssid, with the
 * characters typed so far in key (key_length of them, never more than
 * NETWORK_KEY_MAX, wiped whenever the field closes or the key is handed
 * to the system extension, which saves it on its thread, tells the daemon
 * and joins; the join's answer comes here as the bar's own).
 *
 * The saved networks (saved, saved_count) as the system extension's thread
 * last read them, asked for each time the page comes (nothing here reads
 * the user's store on the event loop); before the first reading a network
 * that asks for a key is joined, and a join without a saved key opens the
 * key field.
 *
 * The waiting slot: pending_request (KL_BACKEND_NETWORK_REQUEST_NONE when
 * empty) and pending_ssid, sent when the outstanding request is answered.
 *
 * connecting is the network the user chose to join, from the choice (a
 * join sent, waiting in the slot, or behind its key being saved) until the
 * join is answered or given up; empty otherwise.  The page shows it as
 * being connected to.
 *
 * opened_ms is when the watch was made and heard is 1 once the daemon's
 * state has said it is reachable: until then, for NETWORK_START_GRACE_MS,
 * a daemon still starting (or busy joining the network it knows) is said
 * to be starting, not unavailable; grace_over is 1 once that time has
 * passed and the frame was drawn again, which grace_timer (armed when the
 * watch is made) does.
 *
 * switch_until is when the switch shows the state again after the answer
 * to its request (0 before the answer), switch_timer armed for it.
 *
 * scan_holders counts who asks for scans: the page and each network object
 * of the system extension that asked (system.c); while it is not 0 the watch
 * is asked to keep the radios scanning, and its going from 0 to 1 and back
 * is what the watch is told.  scan_fresh is 1 once a scan arrived since the
 * page came, so that an empty list says "Looking for networks..." until the
 * first one comes.
 *
 * The details: when they were last asked to be read (info_asked_ms,
 * kwl_milliseconds' clock; info_timer asks again NETWORK_INFO_REFRESH_MS
 * later while the page shows), their rows as last worked out (info_rows,
 * info_count), and the sample of the last reading for the rates
 * (info_sample).
 *
 * page_open is 1 while the Wi-Fi page of the system indicator's popup shows,
 * which holds the scans and reads the details as above.  field_key_taken is
 * the key the page's field took last, whose release is taken too.  When the
 * field opens or refuses a key, reveal_pending asks the next drawing to find
 * the field (reveal_y, reveal_height of the right pane), and reveal_timer
 * scrolls to it after that drawing.
 *
 * It lives as long as the compositor; the page's rows are laid out again each
 * time the page is drawn, so they always show the state last read.
 */
struct network_view {
	struct kl_backend_network *watch;
	unsigned opened;
	uint64_t opened_ms;
	unsigned heard;
	unsigned grace_over;
	struct kwl_timer grace_timer;
	struct kl_backend_network_state state;
	struct kl_backend_network_ap scan[KL_BACKEND_NETWORK_SCAN_MAX];
	size_t scan_count;
	struct network_row rows[NETWORK_ROWS_MAX];
	unsigned row_count;
	struct kwl_plane_places icons;
	int32_t icon_width;
	int32_t icon_height;
	unsigned icon_logged;
	char failure[192];
	unsigned switch_wanted;
	uint64_t switch_until;
	struct kwl_timer switch_timer;
	char joining[KL_BACKEND_NETWORK_SSID_MAX];
	unsigned joining_typed;
	unsigned key_open;
	char key_ssid[KL_BACKEND_NETWORK_SSID_MAX];
	char key[NETWORK_KEY_MAX + 1U];
	size_t key_length;
	char saved[KL_BACKEND_NETWORK_SCAN_MAX][KL_BACKEND_NETWORK_SSID_MAX];
	size_t saved_count;
	unsigned pending_request;
	char pending_ssid[KL_BACKEND_NETWORK_SSID_MAX];
	char connecting[KL_BACKEND_NETWORK_SSID_MAX];
	unsigned scan_holders;
	unsigned scan_fresh;
	uint64_t info_asked_ms;
	struct kwl_timer info_timer;
	struct kwl_network_info_row info_rows[KWL_NETWORK_INFO_ROWS];
	unsigned info_count;
	struct kwl_network_info_sample info_sample;
	unsigned page_open;
	uint32_t field_key_taken;
	unsigned reveal_pending;
	int32_t reveal_y;
	int32_t reveal_height;
	struct kwl_timer reveal_timer;
};

/*
 * The one view of the network.  Only the event loop's thread touches it
 * (the ticks, the drawing, the input).
 */
static struct network_view network_view;

/*
 * The characters each key types into the key field, without and with Shift
 * (US layout, as the greeter's password field); 0 for none.
 */
static const char network_plain[NETWORK_KEYS] = {
	0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 0, 0,
	'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 0, 0,
	'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
	'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, 0, 0, ' '
};
static const char network_shifted[NETWORK_KEYS] = {
	0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 0, 0,
	'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 0, 0,
	'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
	'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, 0, 0, ' '
};

static void network_add_row(enum network_row_kind kind, const char *text, int32_t height, unsigned ap);
static void network_state_text(const struct kl_backend_network_state *state, char *text, size_t size);
static void network_request(struct kwl_server *server, unsigned request, const char *ssid);
static void network_log_state(void);
static unsigned network_switch_on(void);
static void network_switch_settle(struct kwl_server *server, int expired);
static void network_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t at_ms);
static void network_grace_fired(void *context, struct kwl_timer *timer);
static void network_switch_fired(void *context, struct kwl_timer *timer);
static void network_info_fired(void *context, struct kwl_timer *timer);
static void network_draw_fan(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t middle, unsigned lit, const float *ink, float faint);
static void network_draw_wired(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t middle, const float *ink);
static void network_draw_key_field(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, int32_t width, int32_t height, const char *mask);
static unsigned network_strength(int rssi);
static const char *network_request_name(unsigned request);
static const char *network_request_phrase(unsigned request);
static const char *network_wifi_name(unsigned wifi);
static void network_choose_ap(struct kwl_server *server, unsigned ap);
static int network_key_saved(const char *ssid);
static void network_key_open(struct kwl_server *server, const char *ssid);
static void network_key_close(void);
static void network_key_type(struct kwl_server *server, uint32_t key);
static void network_key_submit(struct kwl_server *server);
static void network_notify_failure(struct kwl_server *server, const char *ssid);
static void network_key_wipe(void);
static void network_finished(struct kwl_server *server, unsigned request, int error);
static void network_send_waiting(struct kwl_server *server);
static void network_connecting(const char *ssid);
static void network_add_wrapped(struct kwl_server *server, const char *text, int32_t width, unsigned most, int32_t height, enum network_row_kind kind);
static unsigned network_lit(const struct kl_backend_network_state *state);
static unsigned network_icon_look(void);
static int network_page_joined(void);
static void network_page_place(void);
static int32_t network_page_height(void);
static int32_t network_page_left(struct kwl_server *server, int32_t width);
static int32_t network_page_right(struct kwl_server *server, int32_t width);
static void network_page_key_rows(struct kwl_server *server, int32_t width);
static const struct network_row *network_page_row(enum network_row_kind kind, int32_t y);
static unsigned network_hash(const char *ssid);
static const char *network_page_title(void);
static void network_page_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void network_page_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static void network_page_draw_row(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, const struct network_row *row, int32_t inset);
static void network_page_draw_icon(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t middle);
static void network_page_draw_network(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, const struct network_row *row);
static void network_page_find_field(void);
static void network_page_act(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);
static int network_page_key(struct kwl_server *server, uint32_t key, uint32_t state);
static void network_page_opened(struct kwl_server *server);
static void network_page_closed(struct kwl_server *server);
static void network_page_head(struct kwl_server *server, struct kwl_status_head *head);
static void network_page_head_act(struct kwl_server *server);
static void network_reveal_fired(void *context, struct kwl_timer *timer);

/* The Wi-Fi page of the system indicator's popup (status-panel.c): the network in use at the left, the others and the key field at the right. */
const struct kwl_status_page_ops kwl_status_wifi_page = {
	"wifi",
	"wifi",
	KWL_STATUS_SIDE,
	1U,
	network_page_title,
	network_page_layout,
	network_page_draw,
	network_page_act,
	NULL,
	NULL,
	network_page_key,
	network_page_opened,
	network_page_closed,
	network_page_head,
	network_page_head_act,
	NULL
};

/*
 * Reads what the network watch has brought since the last tick, and makes
 * the watch on the desktop's first tick.
 */
void
kwl_network_tick(
	struct kwl_server *server)
{
	unsigned changed;
	unsigned request;
	unsigned other;
	unsigned look_before;
	unsigned look;
	int owned;
	int error;

	/* The watch, once (libkeiland-backend connects to the daemon when it can); holders before it are told to it, and the start's grace begins. */
	if (!network_view.opened) {
		network_view.opened = 1;
		network_view.opened_ms = kwl_milliseconds();
		network_timer_set(server, &network_view.grace_timer, network_view.opened_ms + NETWORK_START_GRACE_MS);
		network_view.watch = kl_backend_network_open();
		if (network_view.watch != NULL && network_view.scan_holders != 0U)
			(void)kl_backend_network_set_scanning(network_view.watch, 1U);
	}

	/* No watch could be made (no memory): the icon stays pale. */
	if (network_view.watch == NULL)
		return;

	/*
	 * What arrived, only after a wake (the daemon's link thread writes the
	 * pipe when it has queued something); with nothing, the switch may
	 * still have waited long enough.
	 */
	changed = 0U;
	if (server->woken)
		(void)kl_backend_network_update(network_view.watch, &changed);
	if (changed == 0) {
		network_switch_settle(server, 0);
		return;
	}

	/* What the bar's icon shows before the news. */
	look_before = network_icon_look();

	/* A new state redraws the icon and the page. */
	if ((changed & KL_BACKEND_NETWORK_CHANGED_STATE) != 0) {
		kl_backend_network_get_state(network_view.watch, &network_view.state);
		if (network_view.state.reachable)
			network_view.heard = 1U;
		network_log_state();
	}

	/* The switch follows the new state. */
	network_switch_settle(server, 0);

	/* A new scan redraws the page's networks. */
	if ((changed & KL_BACKEND_NETWORK_CHANGED_SCAN) != 0) {
		network_view.scan_count = kl_backend_network_get_scan(network_view.watch, network_view.scan, KL_BACKEND_NETWORK_SCAN_MAX);
		if (network_view.scan_count > KL_BACKEND_NETWORK_SCAN_MAX)
			network_view.scan_count = KL_BACKEND_NETWORK_SCAN_MAX;
		printf("KWL NETWORK scan count=%u\n", (unsigned)network_view.scan_count);
		network_view.scan_fresh = 1U;
	}

	/* The system extension's network objects hear the new state and scan (system.c). */
	kwl_system_network_changed(server, changed);

	/*
	 * A request that finished: the extension's goes to it (and what waits in
	 * the slot is sent), the system bar's says its failure and sends what
	 * waited for it.
	 */
	if ((changed & KL_BACKEND_NETWORK_CHANGED_DONE) != 0) {
		request = kl_backend_network_get_request(network_view.watch, &error);
		printf("KWL NETWORK done request=%s error=%d\n", network_request_name(request), error);
		owned = kwl_system_network_done(server, request, error, network_view.joining);
		if (owned) {
			network_send_waiting(server);
		} else {
			network_finished(server, request, error);
		}

		/* The daemon takes a request again: the extension's step held up for it goes now (system.c). */
		kwl_system_network_free(server);
	}

	/* A changed icon or a finished request draws the frame again; a new state or list alone only the popup's pages that name them. */
	look = network_icon_look();
	other = changed & ~(KL_BACKEND_NETWORK_CHANGED_STATE | KL_BACKEND_NETWORK_CHANGED_SCAN);
	if (other != 0U || look != look_before) {
		server->dirty = 1;
	} else {
		kwl_status_panel_damage_page(server, KWL_STATUS_CONTROLS);
		kwl_status_panel_damage_page(server, KWL_STATUS_WIFI);
	}
}

/*
 * Draws the network's icon at x (its left edge) in a bar whose top is at
 * top, in the bar's ink: Wi-Fi bars or the wired tree.  The bar is the
 * system bar, or a head's on the output the pass draws (ws113-p015).
 */
void
kwl_network_draw_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t top,
	const float *ink)
{
	const struct kl_backend_network_state *state;
	unsigned lit;
	int32_t middle;

	/* Where the icon is on this output's bar (a little larger than the drawing). */
	kwl_plane_place(&network_view.icons, server->view_output, x - 5, top);
	network_view.icon_width = 30;
	network_view.icon_height = KWL_GLASS_BAR - 6;
	if (!network_view.icon_logged && server->view_output == KWL_PLANE_ANCHOR) {
		network_view.icon_logged = 1;
		printf("KWL NETWORK icon x=%d y=%d width=%d height=%d\n", x - 5, top + 3, network_view.icon_width, network_view.icon_height);
	}

	middle = top + KWL_GLASS_BAR_MIDDLE;

	/* A wired connection is the tree. */
	state = &network_view.state;
	if (state->connected && state->kind == KL_BACKEND_NETWORK_WIRED) {
		network_draw_wired(server, command, x, middle, ink);
		return;
	}

	/* A connected Wi-Fi's fan is lit as far as its signal is strong. */
	if (state->connected && state->kind == KL_BACKEND_NETWORK_WIFI) {
		lit = network_lit(state);
		network_draw_fan(server, command, x, middle, lit, ink, 0.30f);
		return;
	}

	/* Anything else is a pale fan; Wi-Fi that is off is struck through. */
	network_draw_fan(server, command, x, middle, 0, ink, 0.30f);
	if (state->reachable && state->wifi == KL_BACKEND_WIFI_OFF)
		glass_draw_solid(server, command, (float)(x - 1), (float)(middle - 1), 22.0f, 2.0f, 1.0f, ink);
}

/*
 * Gives what the bar's icon draws, as a number that changes when the drawing
 * does: the wired tree, the fan with its lit parts, or the pale fan with or
 * without its strike.
 */
static unsigned
network_icon_look(void)
{
	const struct kl_backend_network_state *state;
	unsigned lit;

	/* The tree. */
	state = &network_view.state;
	if (state->connected && state->kind == KL_BACKEND_NETWORK_WIRED)
		return 1U;

	/* A connected Wi-Fi's fan, by its lit parts. */
	if (state->connected && state->kind == KL_BACKEND_NETWORK_WIFI) {
		lit = network_lit(state);
		return 16U + lit;
	}

	/* A pale fan, struck through while Wi-Fi is off. */
	if (state->reachable && state->wifi == KL_BACKEND_WIFI_OFF)
		return 2U;

	/* Succeeded: the pale fan. */
	return 3U;
}

/* Tells how many parts of the fan a joined Wi-Fi's signal lights (all without a scan of its network). */
static unsigned
network_lit(
	const struct kl_backend_network_state *state)
{
	unsigned lit;
	unsigned index;
	int differs;

	/* The signal of its scan's entry. */
	lit = 4U;
	for (index = 0; index < network_view.scan_count; index++) {
		differs = strcmp(network_view.scan[index].ssid, state->ssid);
		if (differs == 0)
			lit = network_strength(network_view.scan[index].rssi);
	}

	/* Succeeded: the parts lit. */
	return lit;
}

/*
 * Gives the status panel the network's row (status-panel.c): whether
 * there is a Wi-Fi radio to switch, the switch's position, and the line of
 * the network's state.
 */
void
kwl_network_panel_state(
	unsigned *usable,
	unsigned *on,
	char *text,
	size_t size)
{
	/* A radio to switch: the daemon is reached and there is Wi-Fi hardware. */
	*usable = 0U;
	if (network_view.state.reachable && network_view.state.wifi != KL_BACKEND_WIFI_ABSENT)
		*usable = 1U;

	/* The switch; there is nothing on without a radio. */
	*on = 0U;
	if (*usable)
		*on = network_switch_on();

	/* A machine without a radio shows its cable's connection, and any other the Wi-Fi's state. */
	if (network_view.state.reachable && !*usable && network_view.state.wired[0] != '\0') {
		(void)kl_tr_format(text, size, kl_tr("Wired ({1}): connected"), network_view.state.wired, (const char *)NULL);
	} else if (network_view.state.reachable && !*usable) {
		(void)snprintf(text, size, "%s", kl_tr("Wired: not connected"));
	} else {
		network_state_text(&network_view.state, text, size);
	}
}

/*
 * Gives the words of the network's state without the words round its name:
 * the joined network's name alone, and in any other state what
 * kwl_network_panel_state says.
 */
void
kwl_network_tile_words(
	char *text,
	size_t size)
{
	unsigned usable;
	unsigned on;

	/* A joined network is named by its name alone. */
	if (network_view.state.reachable && network_view.state.wifi == KL_BACKEND_WIFI_CONNECTED) {
		(void)snprintf(text, size, "%s", network_view.state.ssid);
		return;
	}

	/* Anything else reads as the line beside the switch. */
	kwl_network_panel_state(&usable, &on, text, size);
}

/* Turns the Wi-Fi on or off from the status panel. */
void
kwl_network_panel_switch(
	struct kwl_server *server)
{
	unsigned wanted;
	unsigned on;

	/* Nothing to switch without a radio. */
	if (!network_view.state.reachable || network_view.state.wifi == KL_BACKEND_WIFI_ABSENT)
		return;

	/*
	 * Off turns on, anything else turns off; the switch shows the new
	 * position at once and keeps it until the state agrees (turning the
	 * radio on takes a second).
	 */
	on = network_switch_on();
	wanted = KL_BACKEND_NETWORK_REQUEST_WIFI_OFF;
	network_view.switch_wanted = 1U;
	if (on == 0U) {
		wanted = KL_BACKEND_NETWORK_REQUEST_WIFI_ON;
		network_view.switch_wanted = 2U;
	}

	/* Held until the answer, then a few seconds more. */
	network_view.switch_until = 0U;
	network_timer_set(server, &network_view.switch_timer, UINT64_MAX);
	network_request(server, wanted, NULL);
}

/*
 * Takes a key for the Wi-Fi page's key field, ahead of every window and the
 * input method (the on-screen keyboard's keys come only here).  Returns 1
 * when the key was the field's.
 */
int
kwl_network_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	int taken;

	/* Only while the page shows. */
	if (!network_view.page_open)
		return 0;

	/* Succeeded: whether the field took it. */
	taken = network_page_key(server, key, state);
	return taken;
}

/*
 * Tells whether the Wi-Fi page's key field is open: a network's passphrase
 * is typed into it, and stays out of the log (input-secret.c).
 */
int
kwl_network_secret(void)
{
	/* Without the page there is no field. */
	if (!network_view.page_open)
		return 0;

	/* Succeeded: whether the field shows. */
	return (int)network_view.key_open;
}

/*
 * Stops watching the network at the compositor's end (after the system
 * extension, which uses the watch, has closed): its connections' thread
 * ends.
 */
void
kwl_network_close(
	void)
{
	/* Only an open one. */
	if (network_view.watch == NULL)
		return;
	kl_backend_network_close(network_view.watch);
	network_view.watch = NULL;
}

/*
 * Gives the network watch for the system extension (system.c), NULL before
 * the desktop's first tick or when it could not be made.
 */
struct kl_backend_network *
kwl_network_watch(
	void)
{
	/* The watch, shared. */
	return network_view.watch;
}

/*
 * Copies the network's state as the watch last reported it (all zero
 * before the first report: the daemon not reached).
 */
void
kwl_network_state(
	struct kl_backend_network_state *state)
{
	/* The state last read. */
	*state = network_view.state;
}

/*
 * Copies up to capacity networks of the last scan and returns how many
 * were copied.
 */
size_t
kwl_network_scan(
	struct kl_backend_network_ap *aps,
	size_t capacity)
{
	size_t count;

	/* As many as there are and fit. */
	count = network_view.scan_count;
	if (count > capacity)
		count = capacity;
	memcpy(aps, network_view.scan, count * sizeof(aps[0]));

	/* Succeeded: the networks are copied. */
	return count;
}

/*
 * Says that a key the key field handed to the system extension could not
 * be saved, or its network not told or joined, and gives up the join.
 */
void
kwl_network_key_failed(
	struct kwl_server *server,
	const char *ssid,
	int error)
{
	/* The failure on the page (a store that could not be written says so), and no network shown as being joined. */
	if (error == KWL_NETWORK_STORE_FAILED) {
		(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("Could not save the key of {1}"), ssid, (const char *)NULL);
	} else {
		(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("Could not join {1} ({2})"), ssid, strerror(error), (const char *)NULL);
	}
	network_connecting(NULL);
	network_notify_failure(server, ssid);
	server->dirty = 1;
	printf("KWL NETWORK key failed error=%d\n", error);
}

/*
 * Keeps the saved networks the system extension's thread read.
 */
void
kwl_network_saved(
	struct kwl_server *server,
	char (*ssids)[KL_BACKEND_NETWORK_SSID_MAX],
	size_t count)
{
	UNUSED_PARAMETER(server);

	/* As many as are kept. */
	if (count > KL_BACKEND_NETWORK_SCAN_MAX)
		count = KL_BACKEND_NETWORK_SCAN_MAX;
	memcpy(network_view.saved, ssids, count * sizeof(network_view.saved[0]));
	network_view.saved_count = count;
	printf("KWL NETWORK saved count=%u\n", (unsigned)count);
}

/*
 * Counts one more holder of the scans (on 1) or one fewer (on 0): the
 * Wi-Fi page, or a network object that asked (system.c).  The
 * watch is asked to keep the radios scanning while any holder is there.
 */
void
kwl_network_scan_hold(
	unsigned on)
{
	/* One more: the first holder starts the asking. */
	if (on != 0U) {
		network_view.scan_holders++;
		printf("KWL NETWORK scan holders=%u\n", network_view.scan_holders);
		if (network_view.scan_holders == 1U && network_view.watch != NULL)
			(void)kl_backend_network_set_scanning(network_view.watch, 1U);
		return;
	}

	/* One fewer than none is a holder counted twice: nothing changes. */
	if (network_view.scan_holders == 0U)
		return;

	/* One fewer: the last holder ends the asking. */
	network_view.scan_holders--;
	printf("KWL NETWORK scan holders=%u\n", network_view.scan_holders);
	if (network_view.scan_holders == 0U && network_view.watch != NULL)
		(void)kl_backend_network_set_scanning(network_view.watch, 0U);
}

/*
 * Takes a reading of the interfaces and the DNS servers the system
 * extension's thread made (system.c), and works out the details' rows from
 * it while the Wi-Fi page shows.
 */
void
kwl_network_details(
	struct kwl_server *server,
	const struct kl_backend_network_link *links,
	size_t link_count,
	const char (*dns)[KL_BACKEND_NETWORK_ADDRESS_MAX],
	size_t dns_count)
{
	struct kwl_network_info_input input;

	/* Only while the Wi-Fi page shows. */
	if (!network_view.page_open)
		return;

	/* The reading's counts are of what there is; only what was copied is read. */
	if (link_count > KL_BACKEND_NETWORK_LINKS_MAX)
		link_count = KL_BACKEND_NETWORK_LINKS_MAX;
	if (dns_count > KL_BACKEND_NETWORK_DNS_MAX)
		dns_count = KL_BACKEND_NETWORK_DNS_MAX;

	/* The rows, from the watch's state and scan and this reading. */
	memset(&input, 0, sizeof(input));
	input.state = &network_view.state;
	input.scan = network_view.scan;
	input.scan_count = network_view.scan_count;
	input.links = links;
	input.link_count = link_count;
	input.dns = dns;
	input.dns_count = dns_count;
	input.now_ms = kwl_milliseconds();
	network_view.info_count = kwl_network_info_build(&input, &network_view.info_sample, network_view.info_rows, KWL_NETWORK_INFO_ROWS);

	/* The page is drawn again, and only their number logged. */
	kwl_status_panel_damage_page(server, KWL_STATUS_WIFI);
	printf("KWL NETWORK info rows=%u\n", network_view.info_count);
}

/* Adds one row (while there is room). */
static void
network_add_row(
	enum network_row_kind kind,
	const char *text,
	int32_t height,
	unsigned ap)
{
	struct network_row *row;

	/* A full pane takes no more rows. */
	if (network_view.row_count >= NETWORK_ROWS_MAX)
		return;

	/* The row. */
	row = &network_view.rows[network_view.row_count];
	memset(row, 0, sizeof(*row));
	row->kind = kind;
	(void)snprintf(row->text, sizeof(row->text), "%s", text);
	row->height = height;
	row->ap = ap;
	network_view.row_count++;
}

/* Adds a text wrapped into rows of a kind, at most some lines, the last cut where it is drawn. */
static void
network_add_wrapped(
	struct kwl_server *server,
	const char *text,
	int32_t width,
	unsigned most,
	int32_t height,
	enum network_row_kind kind)
{
	char line[sizeof(network_view.failure)];
	size_t start[NETWORK_FAILURE_LINES];
	size_t length[NETWORK_FAILURE_LINES];
	unsigned lines;
	unsigned index;

	/* No more lines than there is room to note. */
	if (most > NETWORK_FAILURE_LINES)
		most = NETWORK_FAILURE_LINES;

	/* A row for each line. */
	lines = kwl_text_wrap(server, SIZE_BAR, text, width, most, start, length);
	for (index = 0; index < lines; index++) {
		(void)snprintf(line, sizeof(line), "%.*s", (int)length[index], text + start[index]);
		network_add_row(kind, line, height, 0U);
	}
}

/* Writes the line under the switch: what the Wi-Fi is doing, or why there is none. */
static void
network_state_text(
	const struct kl_backend_network_state *state,
	char *text,
	size_t size)
{
	/* The daemon not heard from yet just after the start: it is starting. */
	if (!state->reachable && !network_view.heard && !network_view.grace_over) {
		(void)snprintf(text, size, "%s", kl_tr("Starting the service..."));
		return;
	}

	/* The daemon cannot be reached. */
	if (!state->reachable) {
		(void)snprintf(text, size, "%s", kl_tr("Service not available"));
		return;
	}

	/* The Wi-Fi's own state. */
	switch (state->wifi) {
	case KL_BACKEND_WIFI_ABSENT:
		(void)snprintf(text, size, "%s", kl_tr("No Wi-Fi hardware"));
		break;
	case KL_BACKEND_WIFI_OFF:
		(void)snprintf(text, size, "%s", kl_tr("Wi-Fi is off"));
		break;
	case KL_BACKEND_WIFI_SEARCHING:
		(void)snprintf(text, size, "%s", kl_tr("Looking for a network..."));
		break;
	case KL_BACKEND_WIFI_CONNECTING:
		(void)kl_tr_format(text, size, kl_tr("Connecting to {1}..."), state->ssid, (const char *)NULL);
		break;
	case KL_BACKEND_WIFI_CONNECTED:
		(void)kl_tr_format(text, size, kl_tr("Connected to {1}"), state->ssid, (const char *)NULL);
		break;
	default:
		(void)snprintf(text, size, "%s", kl_tr("Not connected"));
		break;
	}
}

/* Sends a request through libkeiland-backend, and says on the page when it cannot be sent. */
static void
network_request(
	struct kwl_server *server,
	unsigned request,
	const char *ssid)
{
	int error;

	/* No watch, no request. */
	if (network_view.watch == NULL)
		return;

	/* The user acts again: the failure of the last action goes (BUG-187). */
	network_view.failure[0] = '\0';

	/* A join's network is kept for the failure line. */
	network_view.joining[0] = '\0';
	network_view.joining_typed = 0U;
	if (ssid != NULL)
		(void)snprintf(network_view.joining, sizeof(network_view.joining), "%s", ssid);

	/*
	 * A join shows its network as being connected to; leaving the Wi-Fi
	 * (disconnect, the switch off) ends any join the user was waiting for.
	 */
	if (request == KL_BACKEND_NETWORK_REQUEST_JOIN)
		network_connecting(network_view.joining);
	if (request == KL_BACKEND_NETWORK_REQUEST_DISCONNECT || request == KL_BACKEND_NETWORK_REQUEST_WIFI_OFF)
		network_connecting(NULL);

	/* The request; the answer comes through the ticks. */
	error = kl_backend_network_request(network_view.watch, request, ssid);
	printf("KWL NETWORK request %s error=%d\n", network_request_name(request), error);
	server->dirty = 1;

	/* A request behind another one waits for its answer (a scan is not kept). */
	if (error == EBUSY && request != KL_BACKEND_NETWORK_REQUEST_SCAN) {
		network_view.pending_request = request;
		(void)snprintf(network_view.pending_ssid, sizeof(network_view.pending_ssid), "%s", network_view.joining);
		return;
	}

	/* A request that could not even be sent is said on the page, and a join that was not sent is not waited for. */
	if (error != 0 && request != KL_BACKEND_NETWORK_REQUEST_SCAN) {
		(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("Could not {1} ({2})"), network_request_phrase(request), strerror(error), (const char *)NULL);
		if (request == KL_BACKEND_NETWORK_REQUEST_JOIN || request == KL_BACKEND_NETWORK_REQUEST_PROFILES)
			network_connecting(NULL);
	}
}

/* Logs the state for the tests. */
static void
network_log_state(
	void)
{
	const struct kl_backend_network_state *state;
	const char *kind;

	/* What carries the connection. */
	state = &network_view.state;
	kind = "none";
	if (state->kind == KL_BACKEND_NETWORK_WIRED)
		kind = "wired";
	if (state->kind == KL_BACKEND_NETWORK_WIFI)
		kind = "wifi";

	/* One line, without the name of the network the user joins. */
	printf("KWL NETWORK state reachable=%u connected=%u kind=%s interface=%s wifi=%s named=%d\n",
	    state->reachable, state->connected, kind, state->interface, network_wifi_name(state->wifi), state->ssid[0] != '\0');
}

/*
 * Draws the bar's Wi-Fi fan (ws099-p034) in a 20-pixel square from x: the
 * whole fan faint, then its first lit parts (1: the dot, up to 4: the dot
 * and its three arcs) in the ink over it.  The dot and the arcs share one
 * centre in icons.c, so the dot is under the middle of the arcs.
 */
static void
network_draw_fan(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t middle,
	unsigned lit,
	const float *ink,
	float faint)
{
	float color[4];

	/* The whole fan, faint. */
	memcpy(color, ink, sizeof(color));
	color[3] = ink[3] * faint;
	glass_draw_icon(server, command, GLASS_ICON_WIFI_4, x, middle - 10, 20U, color);

	/* Nothing lit. */
	if (lit == 0U)
		return;

	/* The lit parts over it. */
	if (lit > 4U)
		lit = 4U;
	glass_draw_icon(server, command, GLASS_ICON_WIFI_1 + lit - 1U, x, middle - 10, 20U, ink);
}

/* Draws the wired connection's icon: a box above two, joined by lines. */
static void
network_draw_wired(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t middle,
	const float *ink)
{
	glass_draw_icon(server, command, GLASS_ICON_WIRED, x, middle - 10, 20U, ink);
}

/*
 * Draws the key field in a box: its accent frame, its pale inside, one mask
 * for each character typed and the cursor.  The key itself is never drawn.
 */
static void
network_draw_key_field(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height,
	const char *mask)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float field[4] = { 1.0f, 1.0f, 1.0f, 0.95f };
	char masked[NETWORK_KEY_MAX * NETWORK_MASK_MAX + 2U];
	float frame[4];
	size_t mask_length;
	size_t length;
	size_t count;
	unsigned framed;

	/* The accent's frame. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.70f, frame);
	framed = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)x, (float)y, (float)width, (float)height, 6.0f, frame);
	kwl_accent_done(server, framed);

	/* The pale inside, one pixel in. */
	glass_draw_solid(server, command, (float)(x + 1), (float)(y + 1), (float)(width - 2), (float)(height - 2), 5.0f, field);

	/* A mask for each character typed, then the cursor. */
	mask_length = strlen(mask);
	length = 0U;
	for (count = 0U; count < network_view.key_length; count++) {
		memcpy(masked + length, mask, mask_length);
		length += mask_length;
	}
	masked[length] = '|';
	masked[length + 1U] = '\0';
	glass_draw_text(server, command, SIZE_BAR, x + 9, y + height / 2 + 5, masked, width - 18, dark);
}

/* Tells how many of four bars a signal lights. */
static unsigned
network_strength(
	int rssi)
{
	/* Strong, good, fair, weak. */
	if (rssi >= -55)
		return 4;
	if (rssi >= -67)
		return 3;
	if (rssi >= -78)
		return 2;

	/* Anything weaker still shows one. */
	return 1;
}

/*
 * Lets the switch show the state again once it agrees with what was asked,
 * or a while after the answer (expired says that while has passed,
 * from the switch's timer).
 */
static void
network_switch_settle(
	struct kwl_server *server,
	int expired)
{
	int agrees;

	/* Nothing asked. */
	if (network_view.switch_wanted == 0U)
		return;

	/* The state agrees, or the answer came long enough ago. */
	agrees = 0;
	if ((network_view.switch_wanted == 2U) == (network_view.state.wifi != KL_BACKEND_WIFI_OFF))
		agrees = 1;
	if (expired && network_view.switch_until != 0U)
		agrees = 1;
	if (!agrees)
		return;

	/* The state again. */
	network_view.switch_wanted = 0U;
	network_view.switch_until = 0U;
	network_timer_set(server, &network_view.switch_timer, UINT64_MAX);
	server->dirty = 1;
	printf("KWL NETWORK switch settled wifi=%u\n", network_view.state.wifi);
}

/* Tells whether the switch shows on: what was asked while it waits (BUG-183), else the state. */
static unsigned
network_switch_on(
	void)
{
	/* Asked on, or off. */
	if (network_view.switch_wanted == 2U)
		return 1U;
	if (network_view.switch_wanted == 1U)
		return 0U;

	/* The state. */
	if (network_view.state.wifi != KL_BACKEND_WIFI_OFF)
		return 1U;
	return 0U;
}

/* Names a request, for the log and the failure line. */
static const char *
network_request_name(
	unsigned request)
{
	/* Each request's verb. */
	switch (request) {
	case KL_BACKEND_NETWORK_REQUEST_SCAN:
		return "scan";
	case KL_BACKEND_NETWORK_REQUEST_JOIN:
		return "join";
	case KL_BACKEND_NETWORK_REQUEST_DISCONNECT:
		return "disconnect";
	case KL_BACKEND_NETWORK_REQUEST_WIFI_ON:
		return "turn Wi-Fi on";
	case KL_BACKEND_NETWORK_REQUEST_WIFI_OFF:
		return "turn Wi-Fi off";
	case KL_BACKEND_NETWORK_REQUEST_PROFILES:
		return "save the key";
	case KL_BACKEND_NETWORK_REQUEST_WIRED:
		return "configure wired";
	default:
		break;
	}

	/* No request. */
	return "none";
}

/* Says what a request was meant to do, in the desktop's language, for the failure line ("Could not ..."). */
static const char *
network_request_phrase(
	unsigned request)
{
	/* Each request's words. */
	switch (request) {
	case KL_BACKEND_NETWORK_REQUEST_SCAN:
		return kl_trc("network request", "scan");
	case KL_BACKEND_NETWORK_REQUEST_JOIN:
		return kl_trc("network request", "join");
	case KL_BACKEND_NETWORK_REQUEST_DISCONNECT:
		return kl_trc("network request", "disconnect");
	case KL_BACKEND_NETWORK_REQUEST_WIFI_ON:
		return kl_trc("network request", "turn Wi-Fi on");
	case KL_BACKEND_NETWORK_REQUEST_WIFI_OFF:
		return kl_trc("network request", "turn Wi-Fi off");
	case KL_BACKEND_NETWORK_REQUEST_PROFILES:
		return kl_trc("network request", "save the key");
	case KL_BACKEND_NETWORK_REQUEST_WIRED:
		return kl_trc("network request", "configure wired");
	default:
		break;
	}

	/* No request. */
	return kl_trc("network request", "do that");
}

/* Names a Wi-Fi state, for the log. */
static const char *
network_wifi_name(
	unsigned wifi)
{
	/* Each state's name. */
	switch (wifi) {
	case KL_BACKEND_WIFI_OFF:
		return "off";
	case KL_BACKEND_WIFI_SEARCHING:
		return "searching";
	case KL_BACKEND_WIFI_CONNECTING:
		return "connecting";
	case KL_BACKEND_WIFI_CONNECTED:
		return "connected";
	case KL_BACKEND_WIFI_DISCONNECTED:
		return "disconnected";
	default:
		break;
	}

	/* No radio. */
	return "absent";
}

/*
 * Acts on a network chosen on the page: one that asks for a key and has
 * none saved opens the key field; any other is joined with its saved
 * profile.
 */
static void
network_choose_ap(
	struct kwl_server *server,
	unsigned ap)
{
	const struct kl_backend_network_ap *chosen;
	int saved;

	/* The network as the scan last reported it. */
	chosen = &network_view.scan[ap];

	/* A network with a saved key, or one that asks for none, is joined. */
	saved = network_key_saved(chosen->ssid);
	if (saved || !chosen->secured) {
		network_request(server, KL_BACKEND_NETWORK_REQUEST_JOIN, chosen->ssid);
		return;
	}

	/* A key is asked for. */
	network_key_open(server, chosen->ssid);
}

/* Tells whether the user's store had a key for a network when the system extension's thread last read it. */
static int
network_key_saved(
	const char *ssid)
{
	size_t index;
	int differs;

	/* Looks for this one among the saved networks. */
	for (index = 0; index < network_view.saved_count; index++) {
		differs = strcmp(network_view.saved[index], ssid);
		if (differs == 0)
			return 1;
	}

	/* Not saved, or not read yet. */
	return 0;
}

/* Opens the key field for a network, empty. */
static void
network_key_open(
	struct kwl_server *server,
	const char *ssid)
{
	/* The field, for this network, with nothing typed and no failure from before. */
	network_key_wipe();
	(void)snprintf(network_view.key_ssid, sizeof(network_view.key_ssid), "%s", ssid);
	network_view.key_open = 1;
	network_view.failure[0] = '\0';
	if (network_view.page_open)
		network_view.reveal_pending = 1U;
	server->dirty = 1;
	printf("KWL NETWORK key open\n");
}

/* Closes the key field, wiping what was typed. */
static void
network_key_close(
	void)
{
	/* Nothing of the key is kept. */
	network_key_wipe();
	network_view.key_open = 0;
}

/* Types one key into the field: a character, Backspace, Enter or Esc. */
static void
network_key_type(
	struct kwl_server *server,
	uint32_t key)
{
	char character;
	int shift;

	/* Esc closes the field and leaves the popup open. */
	if (key == NETWORK_KEY_ESC) {
		network_key_close();
		server->dirty = 1;
		printf("KWL NETWORK key cancel\n");
		return;
	}

	/* Enter saves the key and joins. */
	if (key == NETWORK_KEY_ENTER || key == NETWORK_KEY_KPENTER) {
		network_key_submit(server);
		return;
	}

	/* Backspace takes back the last character. */
	if (key == NETWORK_KEY_BACKSPACE) {
		/* An empty field has nothing to take back. */
		if (network_view.key_length != 0U) {
			network_view.key_length--;
			network_view.key[network_view.key_length] = '\0';
		}
		server->dirty = 1;
		return;
	}

	/* Keys beyond the table type nothing. */
	if (key >= NETWORK_KEYS)
		return;

	/* Shift, and Caps Lock for the letters. */
	shift = 0;
	if ((server->modifiers & NETWORK_SHIFT) != 0U)
		shift = 1;
	character = network_plain[key];
	if ((server->locked_modifiers & NETWORK_CAPS) != 0U && character >= 'a' && character <= 'z')
		shift = !shift;
	if (shift)
		character = network_shifted[key];
	if (character == 0)
		return;

	/* A full field takes no more. */
	if (network_view.key_length >= NETWORK_KEY_MAX)
		return;

	/* The character. */
	network_view.key[network_view.key_length] = character;
	network_view.key_length++;
	network_view.key[network_view.key_length] = '\0';
	server->dirty = 1;
}

/*
 * Saves the key typed in the user's store, wipes it, and tells the daemon
 * the saved networks changed; the join follows that answer.
 */
static void
network_key_submit(
	struct kwl_server *server)
{
	int error;

	/* A WPA key is 8 to 63 characters; a shorter one is said and kept to finish. */
	if (network_view.key_length < NETWORK_KEY_MIN) {
		(void)snprintf(network_view.failure, sizeof(network_view.failure), "%s", kl_tr("The key must be 8 to 63 characters"));
		if (network_view.page_open)
			network_view.reveal_pending = 1U;
		server->dirty = 1;
		return;
	}

	/* The key, handed to the system extension's thread, which saves it, tells the daemon and joins. */
	error = kwl_system_bar_save_key(server, network_view.key_ssid, network_view.key);
	network_key_wipe();
	if (error != 0) {
		(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("Could not save the key ({1})"), strerror(error), (const char *)NULL);
		printf("KWL NETWORK key save error=%d\n", error);
		server->dirty = 1;
		return;
	}

	/* The log line the tests read (never the key). */
	printf("KWL NETWORK key handed\n");

	/* The field closes; the page says it is connecting from now, and the join's answer comes as the bar's. */
	network_view.key_open = 0;
	(void)snprintf(network_view.joining, sizeof(network_view.joining), "%s", network_view.key_ssid);
	network_view.joining_typed = 1U;
	network_connecting(network_view.key_ssid);
	server->dirty = 1;
}

/*
 * Tells a join that failed by a notification of the compositor's own
 * "Could not join NAME", with the page's failure line as its body.
 */
static void
network_notify_failure(
	struct kwl_server *server,
	const char *ssid)
{
	char title[KWL_NOTIFY_TITLE_MAX + 1U];

	/* The title, then the notification. */
	(void)kl_tr_format(title, sizeof(title), kl_tr("Could not join {1}"), ssid, (const char *)NULL);
	(void)kwl_notify_system_post(server, title, network_view.failure, 0U, NULL);
}

/* Wipes the key field's characters, every byte of it. */
static void
network_key_wipe(
	void)
{
	volatile char *byte;
	size_t index;

	/* Through a volatile pointer, so the stores are not left out as dead. */
	byte = network_view.key;
	for (index = 0; index < sizeof(network_view.key); index++)
		byte[index] = '\0';
	network_view.key_length = 0U;
}

/*
 * Follows a request that finished: says its failure on the page, sends the
 * join that waited for a saved key to reach the daemon, opens the key field
 * for a network the daemon has no key for, and sends the request that
 * waited in the slot.
 */
static void
network_finished(
	struct kwl_server *server,
	unsigned request,
	int error)
{
	unsigned index;
	int asked_key;
	int differs;

	/* No failure from before. */
	network_view.failure[0] = '\0';
	asked_key = 0;

	/* The switch's answer: a failure puts it back at once, a success leaves the state a few seconds to agree. */
	if (request == KL_BACKEND_NETWORK_REQUEST_WIFI_ON || request == KL_BACKEND_NETWORK_REQUEST_WIFI_OFF) {
		network_view.switch_until = kwl_milliseconds() + NETWORK_SWITCH_HOLD_MS;
		network_timer_set(server, &network_view.switch_timer, network_view.switch_until);
		if (error != 0)
			network_view.switch_wanted = 0U;
		server->dirty = 1;
	}

	/* A join answered, joined or not, is no longer waited for (its state, or its failure, shows now). */
	if (request == KL_BACKEND_NETWORK_REQUEST_JOIN)
		network_connecting(NULL);

	/* A join of a network that asks for a key, without one, asks for it. */
	if (error == ENOENT && request == KL_BACKEND_NETWORK_REQUEST_JOIN) {
		for (index = 0; index < network_view.scan_count; index++) {
			/* The scan's entry of the network, when it asks for a key. */
			differs = strcmp(network_view.scan[index].ssid, network_view.joining);
			if (differs == 0 && network_view.scan[index].secured)
				network_key_open(server, network_view.joining);
		}
		asked_key = network_view.key_open;

		/* A network that asks for no key, or is no longer seen, says so. */
		if (!network_view.key_open)
			(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("Could not join {1}: no saved key"), network_view.joining, (const char *)NULL);
	} else if (error == EPERM &&
	    request == KL_BACKEND_NETWORK_REQUEST_JOIN &&
	    network_view.state.wifi == KL_BACKEND_WIFI_OFF) {
		/* networkd refuses a join while Wi-Fi is off. */
		(void)snprintf(network_view.failure, sizeof(network_view.failure), "%s", kl_tr("Wi-Fi is off; turn it on to join"));
	} else if (error == EPERM) {
		/* Only root and the network group may control Wi-Fi (2026-10-02, ws005-p019). */
		(void)snprintf(network_view.failure, sizeof(network_view.failure), "%s", kl_tr("This account may not control Wi-Fi"));
	} else if (error == EACCES && request == KL_BACKEND_NETWORK_REQUEST_JOIN) {
		/* The network refused the key in its handshake: the key field opens again for a new one, and the refusal is said under it (a saved key that was refused is removed, system.c). */
		for (index = 0; index < network_view.scan_count; index++) {
			differs = strcmp(network_view.scan[index].ssid, network_view.joining);
			if (differs == 0 && network_view.scan[index].secured)
				network_key_open(server, network_view.joining);
		}
		if (network_view.joining_typed) {
			(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("{1} did not accept the key"), network_view.joining, (const char *)NULL);
		} else {
			(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("{1} did not accept the key. The saved key was removed."), network_view.joining, (const char *)NULL);
		}
	} else if ((error == EIO || error == ETIMEDOUT) && request == KL_BACKEND_NETWORK_REQUEST_JOIN) {
		/* The Wi-Fi device failed while joining: the key was never checked. */
		(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("The Wi-Fi device failed while joining {1}; the key was not checked and not saved"), network_view.joining, (const char *)NULL);
	} else if (error != 0 && request != KL_BACKEND_NETWORK_REQUEST_SCAN) {
		/* Anything else that failed says the errno's text. */
		(void)kl_tr_format(network_view.failure, sizeof(network_view.failure), kl_tr("Could not {1} ({2})"), network_request_phrase(request), strerror(error), (const char *)NULL);
	}

	/* A join that failed is told by a notification too, the page's words its body; one that asks for a key has not failed. */
	if (request == KL_BACKEND_NETWORK_REQUEST_JOIN &&
	    error != 0 &&
	    !asked_key &&
	    network_view.failure[0] != '\0')
		network_notify_failure(server, network_view.joining);

	/* What waited in the slot is sent now. */
	network_send_waiting(server);
}

/* Sends the request that waited in the slot, if one did. */
static void
network_send_waiting(
	struct kwl_server *server)
{
	unsigned waiting;

	/* Nothing waits. */
	waiting = network_view.pending_request;
	if (waiting == KL_BACKEND_NETWORK_REQUEST_NONE)
		return;
	network_view.pending_request = KL_BACKEND_NETWORK_REQUEST_NONE;

	/* A join names its network; the other requests take none. */
	if (network_view.pending_ssid[0] != '\0') {
		network_request(server, waiting, network_view.pending_ssid);
	} else {
		network_request(server, waiting, NULL);
	}
}

/*
 * Sets the network the page shows as being connected to (NULL: none), and
 * logs each change for the tests.
 */
static void
network_connecting(
	const char *ssid)
{
	int differs;

	/* None, when none was shown: nothing changes. */
	if (ssid == NULL && network_view.connecting[0] == '\0')
		return;

	/* The same network again: nothing changes. */
	if (ssid != NULL) {
		differs = strcmp(ssid, network_view.connecting);
		if (differs == 0)
			return;
	}

	/* The network, or none. */
	network_view.connecting[0] = '\0';
	if (ssid != NULL)
		(void)snprintf(network_view.connecting, sizeof(network_view.connecting), "%s", ssid);

	/* The log line the tests read. */
	printf("KWL NETWORK connecting named=%d\n", network_view.connecting[0] != '\0');
}

/*
 * The start's grace ran out: a daemon still silent is said to be
 * unavailable from now (the frame is drawn again).
 */
static void
network_grace_fired(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;

	/* Only the network's timer comes here. */
	(void)timer;

	/* A daemon heard from meanwhile needs nothing. */
	server = context;
	if (network_view.heard || network_view.grace_over)
		return;

	/* Unavailable from now. */
	network_view.grace_over = 1U;
	server->dirty = 1;
}

/*
 * The while after the switch's answer has passed: the switch shows the
 * state again, whether or not it agrees.
 */
static void
network_switch_fired(
	void *context,
	struct kwl_timer *timer)
{
	/* Only the network's timer comes here. */
	(void)timer;

	/* The settle, its time run out. */
	network_switch_settle(context, 1);
}

/*
 * The details are read again, each NETWORK_INFO_REFRESH_MS while the Wi-Fi
 * page shows.
 */
static void
network_info_fired(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;

	/* Only the network's timer comes here. */
	(void)timer;

	/* Closed meanwhile: no reading. */
	server = context;
	if (!network_view.page_open)
		return;

	/* The reading, and the next. */
	network_view.info_asked_ms = kwl_milliseconds();
	kwl_system_bar_saved(server);
	network_timer_set(server, &network_view.info_timer, network_view.info_asked_ms + NETWORK_INFO_REFRESH_MS);
}

/* Arms one of the view's timers for at_ms (UINT64_MAX: disarms it), all readied the first time. */
static void
network_timer_set(
	struct kwl_server *server,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	/* The timers are readied once. */
	if (network_view.grace_timer.fire == NULL) {
		kwl_timer_init(&network_view.grace_timer, "network-grace", network_grace_fired);
		kwl_timer_init(&network_view.switch_timer, "network-switch", network_switch_fired);
		kwl_timer_init(&network_view.info_timer, "network-info", network_info_fired);
		kwl_timer_init(&network_view.reveal_timer, "network-reveal", network_reveal_fired);
	}

	/* The timer follows the time. */
	kwl_timer_set(server, timer, at_ms);
}

/* Tells whether the Wi-Fi page shows the network in use: joined, with no other being joined. */
static int
network_page_joined(void)
{
	const struct kl_backend_network_state *state;

	/* A joined Wi-Fi of a daemon that answers. */
	state = &network_view.state;
	if (!state->reachable || state->wifi != KL_BACKEND_WIFI_CONNECTED)
		return 0;
	if (state->ssid[0] == '\0')
		return 0;

	/* Another being joined takes its place. */
	if (network_view.connecting[0] != '\0')
		return 0;

	/* Succeeded: it shows. */
	return 1;
}

/* Places the rows of a pane of the Wi-Fi page one under another from its top. */
static void
network_page_place(void)
{
	unsigned index;
	int32_t y;

	/* Each under the last. */
	y = 0;
	for (index = 0; index < network_view.row_count; index++) {
		network_view.rows[index].y = y;
		y += network_view.rows[index].height;
	}
}

/* Gives how tall the rows last placed are. */
static int32_t
network_page_height(void)
{
	const struct network_row *last;

	/* No rows, no height. */
	if (network_view.row_count == 0U)
		return 0;

	/* Succeeded: where the last row ends. */
	last = &network_view.rows[network_view.row_count - 1U];
	return last->y + last->height;
}

/*
 * Lays out the Wi-Fi page's left pane: the fan or the cable, the network in
 * use with its button or what the Wi-Fi is doing, a failure, the details
 * and the wired line.  Returns how tall it is.
 */
static int32_t
network_page_left(
	struct kwl_server *server,
	int32_t width)
{
	char text[160];
	unsigned index;
	int joined;
	int differs;

	/* The icon first. */
	network_view.row_count = 0U;
	network_add_row(NETWORK_ROW_ICON, "", NETWORK_PAGE_ICON, 0U);

	/* The network in use and its button, or what the Wi-Fi is doing. */
	joined = network_page_joined();
	if (joined) {
		network_add_row(NETWORK_ROW_SSID, network_view.state.ssid, NETWORK_PAGE_NAME, 0U);
		network_add_row(NETWORK_ROW_NOTE, kl_tr("Connected"), NETWORK_PAGE_LINE, 0U);
		network_add_row(NETWORK_ROW_SEPARATOR, "", NETWORK_PAGE_GAP, 0U);
		network_add_row(NETWORK_ROW_BUTTON, kl_tr("Disconnect"), NETWORK_PAGE_BUTTON, 0U);
	} else {
		network_state_text(&network_view.state, text, sizeof(text));
		if (network_view.connecting[0] != '\0')
			(void)kl_tr_format(text, sizeof(text), kl_tr("Connecting to {1}..."), network_view.connecting, (const char *)NULL);
		network_add_wrapped(server, text, width, NETWORK_PAGE_STATE_LINES, NETWORK_PAGE_LINE, NETWORK_ROW_NOTE);
	}
	network_add_row(NETWORK_ROW_SEPARATOR, "", NETWORK_PAGE_GAP, 0U);

	/* The last failure (under the key field instead while it is open). */
	if (!network_view.key_open && network_view.failure[0] != '\0')
		network_add_wrapped(server, network_view.failure, width, NETWORK_FAILURE_LINES, NETWORK_PAGE_LINE, NETWORK_ROW_ALERT);

	/* The details read, but for the title, the network's name and the status, which stand above. */
	for (index = 1U; index < network_view.info_count; index++) {
		differs = strcmp(network_view.info_rows[index].label, "Network");
		if (differs == 0)
			continue;
		differs = strcmp(network_view.info_rows[index].label, "Status");
		if (differs == 0)
			continue;
		network_add_row(NETWORK_ROW_DETAIL, "", NETWORK_PAGE_DETAIL, index);
	}

	/* The wired connection's line. */
	if (network_view.state.wired[0] != '\0') {
		(void)kl_tr_format(text, sizeof(text), kl_tr("Wired ({1}): connected"), network_view.state.wired, (const char *)NULL);
	} else {
		(void)snprintf(text, sizeof(text), "%s", kl_tr("Wired: not connected"));
	}
	network_add_row(NETWORK_ROW_WIRED, text, NETWORK_PAGE_DETAIL, 0U);

	/* Succeeded: placed, as tall as its rows. */
	network_page_place();
	return network_page_height();
}

/*
 * Lays out the Wi-Fi page's right pane: the heading, the networks but the
 * one in use (or why there are none), and the key field under the network
 * it is asked for, or at the end when that one is not listed.  Returns how
 * tall it is.
 */
static int32_t
network_page_right(
	struct kwl_server *server,
	int32_t width)
{
	const struct kl_backend_network_state *state;
	char text[160];
	unsigned index;
	unsigned listed;
	unsigned field_shown;
	int joined;
	int differs;

	/* The heading: the other networks while one is in use. */
	state = &network_view.state;
	network_view.row_count = 0U;
	joined = network_page_joined();
	if (joined) {
		network_add_row(NETWORK_ROW_HEADING, kl_tr("Other Networks"), KWL_STATUS_HEADING, 0U);
	} else {
		network_add_row(NETWORK_ROW_HEADING, kl_tr("Networks"), KWL_STATUS_HEADING, 0U);
	}

	/* Without a daemon or a radio that is on, why; before the first scan, that it is looked for. */
	field_shown = 0U;
	if (!state->reachable || state->wifi == KL_BACKEND_WIFI_OFF || state->wifi == KL_BACKEND_WIFI_ABSENT) {
		network_state_text(state, text, sizeof(text));
		network_add_row(NETWORK_ROW_NOTE, text, NETWORK_PAGE_ROW, 0U);
	} else if (!network_view.scan_fresh && network_view.scan_count == 0U) {
		network_add_row(NETWORK_ROW_NOTE, kl_tr("Looking for networks..."), NETWORK_PAGE_ROW, 0U);
	} else {
		/* Each network the scan found but the one in use. */
		listed = 0U;
		for (index = 0; index < network_view.scan_count; index++) {
			if (joined) {
				differs = strcmp(network_view.scan[index].ssid, state->ssid);
				if (differs == 0)
					continue;
			}
			network_add_row(NETWORK_ROW_AP, network_view.scan[index].ssid, NETWORK_PAGE_ROW, index);
			listed++;

			/* The key field under the network it is asked for. */
			if (!network_view.key_open)
				continue;
			differs = strcmp(network_view.scan[index].ssid, network_view.key_ssid);
			if (differs != 0)
				continue;
			network_page_key_rows(server, width);
			field_shown = 1U;
		}

		/* A scan that found nothing, with none in use. */
		if (listed == 0U && !joined)
			network_add_row(NETWORK_ROW_NOTE, kl_tr("No networks found"), NETWORK_PAGE_ROW, 0U);
	}

	/* A network the list does not show keeps its field under the list. */
	if (network_view.key_open && !field_shown)
		network_page_key_rows(server, width);

	/* Succeeded: placed, as tall as its rows. */
	network_page_place();
	return network_page_height();
}

/* Adds the page's key field rows: whose key, the field, how to finish, and a key refused. */
static void
network_page_key_rows(
	struct kwl_server *server,
	int32_t width)
{
	char text[160];

	/* What the field is for, the field, and the keys that finish it. */
	(void)kl_tr_format(text, sizeof(text), kl_tr("Key for {1}"), network_view.key_ssid, (const char *)NULL);
	network_add_row(NETWORK_ROW_NOTE, text, NETWORK_PAGE_NOTE, 0U);
	network_add_row(NETWORK_ROW_KEY, "", NETWORK_PAGE_KEY, 0U);
	network_add_row(NETWORK_ROW_NOTE, kl_tr("Enter: join   Esc: cancel"), NETWORK_PAGE_NOTE, 0U);

	/* A failure is said under the field. */
	if (network_view.failure[0] != '\0')
		network_add_wrapped(server, network_view.failure, width - 2 * NETWORK_PAGE_INSET, NETWORK_FAILURE_LINES, NETWORK_PAGE_LINE, NETWORK_ROW_ALERT);
}

/* Finds the row of a kind placed at y among the rows last laid out, or NULL. */
static const struct network_row *
network_page_row(
	enum network_row_kind kind,
	int32_t y)
{
	unsigned index;

	/* The one there. */
	for (index = 0; index < network_view.row_count; index++) {
		if (network_view.rows[index].kind == kind && network_view.rows[index].y == y)
			return &network_view.rows[index];
	}

	/* None there. */
	return NULL;
}

/* Numbers a network's place by its name (32-bit FNV-1a), so that a press finds it in a list that changed. */
static unsigned
network_hash(
	const char *ssid)
{
	uint32_t hash;

	/* Each byte of the name. */
	hash = 2166136261U;
	for (; *ssid != '\0'; ssid++) {
		hash ^= (unsigned char)*ssid;
		hash *= 16777619U;
	}

	/* Succeeded: the number. */
	return hash;
}

/* Gives the page's title: "Wi-Fi", or "Network" on a machine without a radio to switch. */
static const char *
network_page_title(void)
{
	char text[160];
	unsigned usable;
	unsigned on;

	/* Whether there is a radio. */
	kwl_network_panel_state(&usable, &on, text, sizeof(text));
	if (!usable)
		return kl_tr("Network");

	/* Succeeded: the Wi-Fi's page. */
	return kl_tr("Wi-Fi");
}

/* Lists the places of a pane of the Wi-Fi page that take a press: the button, or each network. */
static void
network_page_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	const struct network_row *row;
	unsigned index;
	unsigned number;
	int32_t wide;

	/* The pane's rows. */
	if (pane == 0U) {
		list->height = network_page_left(server, width - 2 * NETWORK_PAGE_INSET);
	} else {
		list->height = network_page_right(server, width);
	}

	/* A place for the button and for each network. */
	for (index = 0; index < network_view.row_count; index++) {
		row = &network_view.rows[index];
		if (row->kind == NETWORK_ROW_BUTTON) {
			wide = kwl_status_button_width(server, row->text);
			(void)kwl_status_list_add(list, NETWORK_PAGE_DISCONNECT, 0U, "disconnect", NETWORK_PAGE_INSET, row->y, wide, row->height);
		} else if (row->kind == NETWORK_ROW_AP) {
			number = network_hash(row->text);
			(void)kwl_status_list_add(list, NETWORK_PAGE_JOIN, number, "network", 0, row->y, width, row->height);
		}
	}
}

/* Draws a pane of the Wi-Fi page from its rows, and finds the key field's place when asked. */
static void
network_page_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	unsigned index;
	int32_t top;
	struct kwl_status_area inner;
	int32_t inset;

	UNUSED_PARAMETER(list);

	/* The rows of the state last read.  All the left's stand in from its edge; on the right the words alone, as its heading does. */
	inner = *area;
	if (pane == 0U) {
		inner.x += NETWORK_PAGE_INSET;
		inner.width -= 2 * NETWORK_PAGE_INSET;
		(void)network_page_left(server, inner.width);
		inset = 0;
	} else {
		(void)network_page_right(server, inner.width);
		inset = NETWORK_PAGE_INSET;
	}

	/* Each row seen in the pane. */
	for (index = 0; index < network_view.row_count; index++) {
		top = area->y + network_view.rows[index].y;
		if (top + network_view.rows[index].height <= area->top)
			continue;
		if (top >= area->top + area->height)
			continue;
		network_page_draw_row(server, command, &inner, &network_view.rows[index], inset);
	}

	/* The field just opened or refused is scrolled to after this drawing (the popup's layout is then this one). */
	if (pane != 0U && network_view.reveal_pending && network_view.key_open) {
		network_view.reveal_pending = 0U;
		network_page_find_field();
		network_timer_set(server, &network_view.reveal_timer, kwl_milliseconds());
	}
}

/* Draws one row of the Wi-Fi page at its place in a pane. */
static void
network_page_draw_row(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	const struct network_row *row,
	int32_t inset)
{
	const struct kwl_network_info_row *info;
	struct kwl_status_rect rect;
	const char *value;
	int32_t top;
	int32_t baseline;
	int32_t value_x;
	int32_t wide;

	/* The row's top and its words' baseline. */
	top = area->y + row->y;
	baseline = top + row->height / 2 + 5;

	/* What the row shows. */
	switch (row->kind) {
	case NETWORK_ROW_ICON:
		network_page_draw_icon(server, command, area->x, top + row->height / 2);
		break;
	case NETWORK_ROW_SSID:
		glass_draw_text(server, command, SIZE_TITLE, area->x, baseline, row->text, area->width, kwl_status_ink);
		break;
	case NETWORK_ROW_BUTTON:
		wide = kwl_status_button_width(server, row->text);
		rect.x = 0;
		rect.y = row->y;
		rect.width = wide;
		rect.height = row->height;
		kwl_status_draw_button(server, command, area, &rect, row->text);
		break;
	case NETWORK_ROW_DETAIL:
		/* The label at the left, the value at the right; a long value leaves the label its column. */
		info = &network_view.info_rows[row->ap];
		value = kl_tr(info->value);
		wide = glass_text_width(server, SIZE_BAR, value);
		value_x = area->x + area->width - wide;
		if (value_x < area->x + NETWORK_PAGE_LABEL)
			value_x = area->x + NETWORK_PAGE_LABEL;
		glass_draw_text(server, command, SIZE_BAR, area->x, baseline, kl_tr(info->label), value_x - area->x - 4, kwl_status_soft);
		glass_draw_text(server, command, SIZE_BAR, value_x, baseline, value, area->x + area->width - value_x, kwl_status_ink);
		break;
	case NETWORK_ROW_HEADING:
		kwl_status_draw_heading(server, command, area, row->y, row->text);
		break;
	case NETWORK_ROW_AP:
		network_page_draw_network(server, command, area, row);
		break;
	case NETWORK_ROW_KEY:
		network_draw_key_field(server, command, area->x + NETWORK_PAGE_INSET, top + 2, area->width - 2 * NETWORK_PAGE_INSET, row->height - 4, "\xe2\x97\x8f");
		break;
	case NETWORK_ROW_NOTE:
	case NETWORK_ROW_WIRED:
		glass_draw_text(server, command, SIZE_BAR, area->x + inset, baseline, row->text, area->width - 2 * inset, kwl_status_soft);
		break;
	case NETWORK_ROW_ALERT:
		glass_draw_text(server, command, SIZE_BAR, area->x + inset, baseline, row->text, area->width - 2 * inset, kwl_status_warning);
		break;
	default:
		break;
	}
}

/* Draws the left pane's icon: the cable, or the fan lit as far as the signal, struck through when Wi-Fi is off. */
static void
network_page_draw_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t middle)
{
	const struct kl_backend_network_state *state;
	float accent[4];
	unsigned lit;
	unsigned kept;

	/* The accent, drawn as it is. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, 1.0f, accent);
	kept = kwl_accent_as_is(server);

	/* A wired connection, or a machine without a radio, is the cable's tree. */
	state = &network_view.state;
	if ((state->connected && state->kind == KL_BACKEND_NETWORK_WIRED) ||
	    (state->reachable && state->wifi == KL_BACKEND_WIFI_ABSENT)) {
		network_draw_wired(server, command, x, middle, accent);
		kwl_accent_done(server, kept);
		return;
	}

	/* The fan, lit by a joined network's signal, struck through when off. */
	lit = 0U;
	if (state->connected && state->kind == KL_BACKEND_NETWORK_WIFI)
		lit = network_lit(state);
	network_draw_fan(server, command, x, middle, lit, accent, 0.30f);
	if (state->reachable && state->wifi == KL_BACKEND_WIFI_OFF)
		glass_draw_solid(server, command, (float)(x - 1), (float)(middle - 1), 22.0f, 2.0f, 1.0f, accent);

	/* The mapping given back. */
	kwl_accent_done(server, kept);
}

/*
 * Draws a network's row of the right pane: its fan, its name, "Saved" for
 * one with a saved key and a padlock for one that asks for a key, on a pale
 * ground of the accent while its key is asked for.
 */
static void
network_page_draw_network(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	const struct network_row *row)
{
	const struct kl_backend_network_ap *ap;
	struct kwl_status_row shown;
	struct kwl_status_rect rect;
	float accent[4];
	float ground[4];
	unsigned lit;
	unsigned kept;
	int32_t top;
	int differs;
	int saved;

	/* The network and the row's top. */
	ap = &network_view.scan[row->ap];
	top = area->y + row->y;

	/* The pale ground of the network the key is asked for. */
	differs = 1;
	if (network_view.key_open)
		differs = strcmp(ap->ssid, network_view.key_ssid);
	if (differs == 0) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.16f, ground);
		kept = kwl_accent_as_is(server);
		glass_draw_solid(server, command, (float)(area->x + 2), (float)(top + 2), (float)(area->width - 4), (float)(row->height - 4), 9.0f, ground);
		kwl_accent_done(server, kept);
	}

	/* The faint whole fan, where the row's icon draws the lit parts over it. */
	kwl_accent_colour(server, server->dark, KWL_ACCENT_TEXT, 1.0f, accent);
	kept = kwl_accent_as_is(server);
	network_draw_fan(server, command, area->x + NETWORK_PAGE_INSET, top + row->height / 2, 0U, accent, 0.30f);
	kwl_accent_done(server, kept);

	/* The row: the signal, the name, the words and the padlock. */
	lit = network_strength(ap->rssi);
	memset(&shown, 0, sizeof(shown));
	shown.icon = GLASS_ICON_WIFI_1 + lit - 1U;
	shown.name = row->text;
	saved = network_key_saved(ap->ssid);
	if (saved)
		shown.word = kl_tr("Saved");
	shown.mark = GLASS_ICON_COUNT;
	if (ap->secured)
		shown.mark = GLASS_ICON_LOCK;
	rect.x = 0;
	rect.y = row->y;
	rect.width = area->width;
	rect.height = row->height;
	kwl_status_draw_row(server, command, area, &rect, &shown);
}

/* Finds the key field among the right pane's rows: from its network's row (or its words, at the list's end) to its last line. */
static void
network_page_find_field(void)
{
	unsigned index;
	unsigned first;
	unsigned last;
	int differs;

	/* The field. */
	for (index = 0; index < network_view.row_count; index++) {
		if (network_view.rows[index].kind == NETWORK_ROW_KEY)
			break;
	}
	if (index == network_view.row_count || index == 0U)
		return;

	/* From the words above it, and the network above them when it is the one asked for. */
	first = index - 1U;
	if (first > 0U && network_view.rows[first - 1U].kind == NETWORK_ROW_AP) {
		differs = strcmp(network_view.rows[first - 1U].text, network_view.key_ssid);
		if (differs == 0)
			first--;
	}

	/* To the line on how to finish and a failure under it. */
	last = index;
	while (last + 1U < network_view.row_count &&
	       (network_view.rows[last + 1U].kind == NETWORK_ROW_NOTE || network_view.rows[last + 1U].kind == NETWORK_ROW_ALERT))
		last++;

	/* Kept for the reveal. */
	network_view.reveal_y = network_view.rows[first].y;
	network_view.reveal_height = network_view.rows[last].y + network_view.rows[last].height - network_view.reveal_y;
}

/* Takes a press let go on a place: the button leaves the network, a network's row is joined or asks for its key. */
static void
network_page_act(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x)
{
	const struct network_row *row;
	unsigned number;

	UNUSED_PARAMETER(x);

	/* The button. */
	if (item->action == NETWORK_PAGE_DISCONNECT) {
		network_request(server, KL_BACKEND_NETWORK_REQUEST_DISCONNECT, NULL);
		return;
	}

	/* Only a network's row besides. */
	if (item->action != NETWORK_PAGE_JOIN)
		return;

	/*
	 * The list may have changed since the press: the row at that place now
	 * must still be the network pressed.
	 */
	(void)network_page_right(server, item->rect.width);
	row = network_page_row(NETWORK_ROW_AP, item->rect.y);
	if (row == NULL)
		return;
	number = network_hash(row->text);
	if (number != item->index)
		return;

	/* Joined, or its key asked for. */
	network_choose_ap(server, row->ap);
}

/*
 * Takes a key for the Wi-Fi page: while its key field is open the keys type
 * into it, and Esc shuts it alone.  The release of a key it took is taken
 * too, and so are its repeats, which type only while the field is still
 * open: an Enter held down saves a key and does no more.  Super+N goes on
 * to the popup, which closes.  Returns 1 when the key was the page's.
 */
static int
network_page_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	/* The release of a key taken for the field, though the field has shut meanwhile. */
	if (state == 0U && key != 0U && key == network_view.field_key_taken) {
		network_view.field_key_taken = 0U;
		return 1;
	}

	/* The repeats of a key whose press shut the field do nothing more. */
	if (state == NETWORK_KEY_REPEATED && key == network_view.field_key_taken && !network_view.key_open)
		return 1;

	/* With the field shut, every other key goes on. */
	if (!network_view.key_open) {
		if (state != 0U)
			network_view.field_key_taken = 0U;
		return 0;
	}

	/* Releases of other keys are the field's too, and the repeats of a press from before it opened. */
	if (state == 0U)
		return 1;
	if (state == NETWORK_KEY_REPEATED && key != network_view.field_key_taken)
		return 1;

	/* Super+N goes on. */
	if (key == NETWORK_KEY_N && (server->modifiers & NETWORK_SUPER) != 0U)
		return 0;

	/* Into the field. */
	network_view.field_key_taken = key;
	network_key_type(server, key);
	kwl_status_panel_damage_page(server, KWL_STATUS_WIFI);

	/* Succeeded: the key was the field's. */
	return 1;
}

/* The page comes: the saved networks and details read, the radios kept scanning. */
static void
network_page_opened(
	struct kwl_server *server)
{
	/* Only once until it goes. */
	if (network_view.page_open)
		return;
	network_view.page_open = 1U;

	/* A field left open by a join's answer is scrolled to. */
	network_view.reveal_pending = network_view.key_open;

	/* The saved networks and the first reading, and no rate from an earlier showing. */
	kwl_system_bar_saved(server);
	memset(&network_view.info_sample, 0, sizeof(network_view.info_sample));
	network_view.info_count = 0U;
	network_view.info_asked_ms = kwl_milliseconds();
	network_timer_set(server, &network_view.info_timer, network_view.info_asked_ms + NETWORK_INFO_REFRESH_MS);

	/* The page holds the radios scanning until it goes. */
	network_view.scan_fresh = 0U;
	kwl_network_scan_hold(1U);
}

/* The page goes: a key half typed is wiped, the readings and the holding of the scans end. */
static void
network_page_closed(
	struct kwl_server *server)
{
	/* Only a page that came. */
	if (!network_view.page_open)
		return;
	network_view.page_open = 0U;

	/* The field and what was typed into it. */
	network_key_close();
	network_view.field_key_taken = 0U;
	network_view.reveal_pending = 0U;

	/* No more readings, and no more holding. */
	network_timer_set(server, &network_view.info_timer, UINT64_MAX);
	network_timer_set(server, &network_view.reveal_timer, UINT64_MAX);
	kwl_network_scan_hold(0U);
}

/* Gives the head's switch: Wi-Fi's, on a machine with a radio. */
static void
network_page_head(
	struct kwl_server *server,
	struct kwl_status_head *head)
{
	char text[160];
	unsigned usable;
	unsigned on;

	UNUSED_PARAMETER(server);

	/* No switch without a radio. */
	kwl_network_panel_state(&usable, &on, text, sizeof(text));
	head->kind = KWL_STATUS_HEAD_NONE;
	if (!usable)
		return;

	/* The switch as it was asked. */
	head->kind = KWL_STATUS_HEAD_SWITCH;
	head->usable = 1U;
	head->on = on;
}

/* Turns Wi-Fi on or off from the head's switch. */
static void
network_page_head_act(
	struct kwl_server *server)
{
	kwl_network_panel_switch(server);
}

/* Scrolls the right pane to the key field, after the drawing that found its place. */
static void
network_reveal_fired(
	void *context,
	struct kwl_timer *timer)
{
	/* Only the network's timer comes here. */
	(void)timer;

	/* The page or the field went meanwhile. */
	if (!network_view.page_open || !network_view.key_open)
		return;

	/* The field and its words. */
	kwl_status_panel_reveal(context, 1U, network_view.reveal_y, network_view.reveal_height);
}

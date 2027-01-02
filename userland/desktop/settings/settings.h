/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The model of Settings: its pages, the window's layout, the
 * clickable regions of a frame, the history of pages and what the titlebar
 * and the menus show.
 *
 * Nothing here knows about Wayland or Vulkan.  The window's parts
 * (window.h) hand inputs to the interface and show the frames it draws;
 * the host tests drive the same interface and draw its frames into
 * pictures.  The drawing surface is libkeiland's canvas, text and icons
 * (kl_canvas, kl_text, kl_icon; these replaced the file manager's
 * copies that were compiled in before).
 */

#ifndef SETTINGS_SETTINGS_H
#define SETTINGS_SETTINGS_H

#include "storage-scan.h"
#include "storage-trash.h"
#include "wallpaper-own.h"
#include "arrange.h"
#include "rotate.h"
#include "resolution.h"
#include "updates-check.h"
#include "timezone.h"
#include "licenses-load.h"

#include "userland/desktop/open-with/open-with.h"
#include "userland/desktop/libonline/control.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>
#include <time.h>

struct kl_online_answer;

/* The window's size when the compositor leaves it to the program. */
#define SE_WIDTH		1180
#define SE_HEIGHT		800

/* How many clickable regions one frame records. */
#define SE_HITS			512

/* How many pages the history of pages keeps. */
#define SE_HISTORY		64

/* The bytes of a titlebar's text with its NUL, and of one part of the breadcrumb. */
#define SE_TITLEBAR_TEXT	1024
#define SE_TITLEBAR_PART	65

/* How many separate parts of the window a frame drawn by parts draws at most (ui_damage_add). */
#define SE_DAMAGE_PARTS		2

/* How many parts the breadcrumb has at most: Settings and the page. */
#define SE_CRUMBS		2

/* How many things done with the titlebar wait for the main loop at most. */
#define SE_TITLEBAR_EVENTS	16U

/* How many glass panels a frame has at most: the list of pages and the page. */
#define SE_PANELS		2

/*
 * The colours of the interface, the file manager's so that the two
 * windows look alike: quiet slate text, the accent for what is chosen.
 * They are libkeiland's theme of the appearance the compositor told last,
 * with a few of Settings' own (palette.c), and every colour is read through
 * se_palette.
 */
struct se_palette {
	/* The window's ground, at the top and at the bottom (a gradient). */
	kl_color background_top;
	kl_color background_bottom;

	/* A panel and its edge. */
	kl_color panel;
	kl_color panel_edge;

	/* The veils over the compositor's glass: the list's and the page's. */
	kl_color glass_sidebar;
	kl_color glass_page;

	/* A card, its edge, a tile and a tile under the pointer. */
	kl_color card;
	kl_color card_edge;
	kl_color tile;
	kl_color tile_hover;

	/* The text: the main ink, the secondary, the faint, a heading's and an icon's. */
	kl_color text;
	kl_color text_secondary;
	kl_color text_faint;
	kl_color title;
	kl_color icon;

	/* The accent, a selection with and without the keyboard, the pointer's hover and a separator. */
	kl_color accent;
	kl_color selection;
	kl_color selection_inactive;
	kl_color hover;
	kl_color separator;

	/* Good and bad news. */
	kl_color good;
	kl_color bad;

	/* A control's ground and edge, a field's ground, a switch's track when off, a slider's rail, what a control is faded towards when it does nothing, and the ink a pressed control is darkened (or lightened) with. */
	kl_color control;
	kl_color control_edge;
	kl_color field;
	kl_color track;
	kl_color rail;
	kl_color faded;
	kl_color pressed;

	/* The accent as the colour of text on the page. */
	kl_color accent_text;
};

/* The set in use, and made the theme's of now (palette.c). */
extern const struct se_palette *se_palette;
void se_palette_set(void);

#define SE_COLOR_BACKGROUND_TOP	(se_palette->background_top)
#define SE_COLOR_BACKGROUND_BOTTOM	(se_palette->background_bottom)
#define SE_COLOR_PANEL		(se_palette->panel)
#define SE_COLOR_PANEL_EDGE	(se_palette->panel_edge)
#define SE_COLOR_GLASS_SIDEBAR	(se_palette->glass_sidebar)
#define SE_COLOR_GLASS_PAGE	(se_palette->glass_page)
#define SE_COLOR_CARD		(se_palette->card)
#define SE_COLOR_CARD_EDGE	(se_palette->card_edge)
#define SE_COLOR_TILE		(se_palette->tile)
#define SE_COLOR_TILE_HOVER	(se_palette->tile_hover)
#define SE_COLOR_TEXT		(se_palette->text)
#define SE_COLOR_TEXT_SECONDARY	(se_palette->text_secondary)
#define SE_COLOR_TEXT_FAINT	(se_palette->text_faint)
#define SE_COLOR_TITLE		(se_palette->title)
#define SE_COLOR_ICON		(se_palette->icon)
#define SE_COLOR_ACCENT		(se_palette->accent)
#define SE_COLOR_ACCENT_TEXT	(se_palette->accent_text)
#define SE_COLOR_SELECTION	(se_palette->selection)
#define SE_COLOR_SELECTION_INACTIVE	(se_palette->selection_inactive)
#define SE_COLOR_HOVER		(se_palette->hover)
#define SE_COLOR_SEPARATOR	(se_palette->separator)
#define SE_COLOR_GOOD		(se_palette->good)
#define SE_COLOR_BAD		(se_palette->bad)
#define SE_COLOR_CONTROL		(se_palette->control)
#define SE_COLOR_CONTROL_EDGE	(se_palette->control_edge)
#define SE_COLOR_FIELD		(se_palette->field)
#define SE_COLOR_TRACK		(se_palette->track)
#define SE_COLOR_RAIL		(se_palette->rail)
#define SE_COLOR_FADED		(se_palette->faded)
#define SE_COLOR_PRESSED		(se_palette->pressed)

/* The modifier keys held with an input, the program's own bits. */
#define SE_MOD_SHIFT		0x01U
#define SE_MOD_CTRL		0x02U
#define SE_MOD_ALT		0x04U
#define SE_MOD_SUPER		0x08U

/* The pointer buttons, as evdev codes (BTN_LEFT, BTN_RIGHT). */
#define SE_BUTTON_LEFT		0x110U
#define SE_BUTTON_RIGHT		0x111U

/* The evdev codes of the keys the interface acts on. */
#define SE_KEY_ESC		1U
#define SE_KEY_BACKSPACE	14U
#define SE_KEY_TAB		15U
#define SE_KEY_ENTER		28U
#define SE_KEY_LEFTSHIFT	42U
#define SE_KEY_RIGHTSHIFT	54U
#define SE_KEY_SPACE		57U
#define SE_KEY_Q		16U
#define SE_KEY_W		17U
#define SE_KEY_F		33U
#define SE_KEY_HOME		102U
#define SE_KEY_UP		103U
#define SE_KEY_PAGE_UP		104U
#define SE_KEY_LEFT		105U
#define SE_KEY_RIGHT		106U
#define SE_KEY_END		107U
#define SE_KEY_DOWN		108U
#define SE_KEY_PAGE_DOWN	109U

/*
 * The kinds of input the window gives the interface.
 */
enum se_event_type {
	SE_EVENT_MOTION,
	SE_EVENT_BUTTON,
	SE_EVENT_AXIS,
	SE_EVENT_LEAVE,
	SE_EVENT_KEY,
	SE_EVENT_FOCUS,
	SE_EVENT_ACTION,
	SE_EVENT_AXIS_STOP,
	SE_EVENT_TEXT,
	SE_EVENT_TEXT_DELETE,
	SE_EVENT_PREEDIT
};

/* The longest text an input method sends at once, with its NUL (KL_WINDOW_TEXT_MAX). */
#define SE_TEXT_INPUT_MAX	256U

/* What a scroll came from (se_event's source): a wheel, or a touch pad's fingers. */
#define SE_SOURCE_WHEEL		0U
#define SE_SOURCE_FINGER	1U

/*
 * One input: where the pointer is, which button or key, the modifiers
 * held, and a menu's action; a scroll's source and the compositor's time
 * of it (axis_ms, milliseconds: the touch pad's moves keep their own
 * spacing however late they are read).  A wheel's scroll is in scroll
 * (whole units); a touch pad's fingers moved by distance (units, with its
 * fraction, 0 for fingers that have come to the pad and not moved), and
 * scroll is its whole part.  serial is the compositor's serial of a
 * button press.  touch is 1 for the pointer's moves and presses a finger
 * on the touch screen made (a drag of the finger scrolls a pane); touch_us
 * is then when the finger was there (kl_window_event's time, microseconds),
 * and cancelled is 1 for a release the compositor made by taking the finger
 * away (it throws nothing and clicks nothing).
 */
struct se_event {
	unsigned type;
	int x;
	int y;
	uint32_t button;
	int pressed;

	/* A key press that is a held key's repeat. */
	int repeat;
	int scroll;
	double distance;
	uint32_t key;
	uint32_t modifiers;
	uint32_t serial;
	uint64_t time;
	int focused;
	uint32_t action;
	int touch;
	int cancelled;
	uint64_t touch_us;

	/* Where a finger that landed or moved is, x and y not rounded to whole units. */
	double touch_x;
	double touch_y;
	unsigned source;
	uint32_t axis_ms;
	char text[SE_TEXT_INPUT_MAX];
	uint32_t before;

	/* A composed text's cursor, and the code that names its whole text (kl_window_preedit_text). */
	int32_t begin;
	int32_t end;
	uint32_t code;
};

/*
 * The pages, in the order the list of pages shows them.  Home is not in
 * the list; the titlebar's Home control opens it.
 */
enum se_page_id {
	SE_PAGE_HOME,
	SE_PAGE_WIFI,
	SE_PAGE_ETHERNET,
	SE_PAGE_BLUETOOTH,
	SE_PAGE_NETWORK,
	SE_PAGE_APPEARANCE,
	SE_PAGE_WALLPAPER,
	SE_PAGE_NOTIFICATIONS,
	SE_PAGE_APPS,
	SE_PAGE_SOUND,
	SE_PAGE_DISPLAY,
	SE_PAGE_LANGUAGES,
	SE_PAGE_STORAGE,
	SE_PAGE_POWER,
	SE_PAGE_KEYBOARD,
	SE_PAGE_MOUSE,
	SE_PAGE_TOUCHPAD,
	SE_PAGE_PRINTERS,
	SE_PAGE_SHARING,
	SE_PAGE_REMOTE_DESKTOP,
	SE_PAGE_DATE_TIME,
	SE_PAGE_USERS,
	SE_PAGE_CLOUD,
	SE_PAGE_SECURITY_KEYS,
	SE_PAGE_UPDATES,
	SE_PAGE_ABOUT,
	SE_PAGES
};

/*
 * The groups the list of pages is divided into, a thin line between two.
 */
enum se_group {
	SE_GROUP_NONE,
	SE_GROUP_CONNECTIVITY,
	SE_GROUP_PERSONALIZATION,
	SE_GROUP_DEVICES,
	SE_GROUP_SYSTEM
};

/*
 * The line pictures of the pages (glyphs.c), drawn in a square box.
 */
enum se_glyph {
	SE_GLYPH_GRID,
	SE_GLYPH_WIFI,
	SE_GLYPH_ETHERNET,
	SE_GLYPH_BLUETOOTH,
	SE_GLYPH_SHIELD,
	SE_GLYPH_GLOBE,
	SE_GLYPH_PALETTE,
	SE_GLYPH_PICTURE,
	SE_GLYPH_BELL,
	SE_GLYPH_SPEAKER,
	SE_GLYPH_MONITOR,
	SE_GLYPH_DISK,
	SE_GLYPH_BATTERY,
	SE_GLYPH_KEYBOARD,
	SE_GLYPH_MOUSE,
	SE_GLYPH_TOUCHPAD,
	SE_GLYPH_PRINTER,
	SE_GLYPH_SHARE,
	SE_GLYPH_PEOPLE,
	SE_GLYPH_EYE,
	SE_GLYPH_LOCK,
	SE_GLYPH_PERSON,
	SE_GLYPH_REFRESH,
	SE_GLYPH_INFO,
	SE_GLYPH_CHEVRON,
	SE_GLYPH_CLOUD
};

struct se_app;

/*
 * One page of Settings: its identity, where the list shows it, its
 * words, and how it is drawn.
 *
 * The table of pages lives in pages.c for the whole run.  word names the
 * page on the command line (settings network).  draw lays
 * the page's cards out from a top edge within a column and returns the
 * bottom edge of what it drew; press carries out a click on one of the
 * page's own controls (its hit index); key takes a key press first and
 * returns 1 when it used it (a text field has the keyboard); drag
 * follows a press held on one of the page's controls (a slider) through
 * its moves to its release; any may be NULL.
 */
struct se_page {
	unsigned id;
	unsigned group;
	unsigned glyph;
	const char *name;
	const char *summary;
	const char *word;
	const char *keywords;
	int (*draw)(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
	void (*press)(struct se_app *app, int index);
	int (*key)(struct se_app *app, const struct se_event *event);
	void (*drag)(struct se_app *app, int index, int x, unsigned phase);
};

/*
 * The phases of a drag on a page's control (a slider): the press, each
 * move while the button is held, and the release (wherever it lands).
 */
enum se_drag_phase {
	SE_DRAG_START,
	SE_DRAG_MOVE,
	SE_DRAG_END
};

/*
 * The kinds of clickable region a frame records.
 */
enum se_hit_kind {
	SE_HIT_NONE,
	SE_HIT_PAGE_ROW,
	SE_HIT_SIDEBAR,
	SE_HIT_PAGE,
	SE_HIT_TILE,
	SE_HIT_CONTROL,
	SE_HIT_RESULT
};

/*
 * One clickable region of the last frame: where it is, what it is and
 * which one (a page's ID, or a page's own control).
 */
struct se_hit {
	struct kl_rect rect;
	unsigned kind;
	int index;

	/* A slider's place, for the keyboard: how many steps it has (0 for another control), and its knob's middle across the window. */
	int slider;
	int knob;

	/* 1 for a control a finger's drag moves (a slider, a display's card); the finger scrolls the page from any other. */
	int drags;
};

/*
 * The panes of the last frame: the list of pages and the page, each a
 * card standing on the compositor's frosted glass.  A hidden list has no size.
 */
struct se_layout {
	struct kl_rect sidebar;
	struct kl_rect page;
};

/* The kind of glass panel the window has: a card floating in the window. */
#define SE_PANEL_CARD		0U

/*
 * One part of the window that stands on the compositor's frosted glass: its
 * rectangle in the window, its corners' radius and its kind.
 */
struct se_panel {
	struct kl_rect rect;
	int radius;
	unsigned kind;
};

/* How many networks, interfaces, DNS servers and saved networks Settings keeps. */
#define SE_NETWORK_SCAN		KL_NETWORK_SCAN_MAX
#define SE_NETWORK_LINKS	KL_NETWORK_LINKS_MAX
#define SE_NETWORK_DNS		KL_NETWORK_DNS_MAX
#define SE_NETWORK_SAVED	KL_NETWORK_SAVED_MAX

/*
 * The network's requests Settings makes: none, the daemon's (KL_NETWORK_JOIN
 * to KL_NETWORK_WIFI_OFF; no scan), and a key saved and its
 * network joined, which the compositor carries out as one request.
 */
#define SE_NETWORK_NONE		0U
#define SE_NETWORK_SAVE_KEY	6U

/* How many seconds of the network's activity the graph keeps (one sample a second). */
#define SE_USAGE_SAMPLES	120U

/* The bytes of a message the network pages show, and of a key typed (63 characters and its NUL). */
#define SE_MESSAGE		160U
#define SE_KEY_TEXT		64U

/*
 * What a join is: none, a join of a network whose key is saved, or a join
 * with a key just typed (the compositor saves the key, tells the daemon and
 * joins).
 */
enum se_join_step {
	SE_JOIN_NONE,
	SE_JOIN_KEY,
	SE_JOIN_CONNECT
};


/*
 * The network as the network pages show it (network.c keeps it up to date
 * through libkeiland's kl_system_*; the host tests fill it by hand).
 *
 * live is 1 when the desktop offers the network (Keiland's system
 * extension); without it the pages say so.  state and scan are the
 * compositor's last reports, and links, dns and saved its last details,
 * asked for now and then (details_id while asked, details_known once one
 * came).  request is the request outstanding (SE_NETWORK_NONE when none)
 * and request_id the number its answer carries; join_step and join_ssid
 * carry a join through it.  One request goes at a time, the system bar's
 * included: a switch, a disconnect or a join asked for while another
 * request is out waits in one slot -- pending_request (NONE when empty),
 * the join's step and its network -- and is sent when that one is
 * answered (as the system bar does); one
 * the compositor answered busy (the system bar's request was out) waits
 * there until retry_at.  scan_received tells that a scan's report arrived,
 * so an empty list means no network is in reach rather than none looked
 * for yet.  scanning is 1 while the compositor was asked to keep the
 * radios scanning, which it is while a page that lists the networks
 * around is shown (there is no Scan button), and scanning_at
 * is when it was last asked (asked again every 30 seconds: the compositor
 * lets an asking go after a minute).
 * key_ssid names the network whose key is being typed (empty when the key
 * form is closed); key_reveal asks the next frame to scroll the page so
 * that the form, under its network's row, is in sight.  The
 * usage ring holds the bytes a second received and sent, newest at
 * usage_next - 1.
 */
struct se_network {
	int live;
	struct kl_network_state state;
	struct kl_network_ap scan[SE_NETWORK_SCAN];
	size_t scan_count;
	int scan_received;
	int scanning;
	uint64_t scanning_at;
	struct kl_network_link links[SE_NETWORK_LINKS];
	size_t link_count;
	char dns[SE_NETWORK_DNS][KL_NETWORK_ADDRESS_MAX];
	size_t dns_count;
	char saved[SE_NETWORK_SAVED][KL_NETWORK_SSID_MAX];
	size_t saved_count;
	uint32_t details_id;
	int details_known;
	uint64_t details_at;
	unsigned request;
	uint32_t request_id;
	unsigned join_step;
	char join_ssid[KL_NETWORK_SSID_MAX];
	unsigned pending_request;
	unsigned pending_step;
	char pending_ssid[KL_NETWORK_SSID_MAX];
	uint64_t retry_at;
	char key_ssid[KL_NETWORK_SSID_MAX];
	struct kl_field key;
	struct kl_field join_key;
	int wifi_wanted;
	uint64_t wifi_until;
	char wifi_words[96];
	int key_shown;
	int key_reveal;
	char message[SE_MESSAGE];
	int message_bad;
	uint64_t sampled_at;
	uint64_t received_total;
	uint64_t sent_total;
	uint32_t received[SE_USAGE_SAMPLES];
	uint32_t sent[SE_USAGE_SAMPLES];
	unsigned usage_count;
	unsigned usage_next;
	uint32_t wired_request;
};

/*
 * The Ethernet page's editor of a wired interface's IPv4 configuration
 * (wired.c, page-wired.c): the interface being edited (empty
 * while none is), DHCP or a static address (KL_WIRED_*), the fields
 * (address, netmask, router, DNS 1, DNS 2; only the DNS servers count with
 * DHCP), the field with the keyboard, whether an Apply is waiting for its
 * answer (request), and the last message (red when it tells of a failure).
 */
#define SE_WIRED_FIELDS		5
#define SE_WIRED_ADDRESS	0
#define SE_WIRED_NETMASK	1
#define SE_WIRED_ROUTER		2
#define SE_WIRED_DNS1		3
#define SE_WIRED_DNS2		4
struct se_wired {
	char interface[KL_NETWORK_NAME_MAX];
	unsigned mode;
	struct kl_field fields[SE_WIRED_FIELDS];
	int focus;
	int asked;
	uint32_t request;
	char message[SE_MESSAGE];
	int message_bad;
};

/*
 * The Storage page's analysis and Trash (storage.c, page-storage.c): the
 * folder analysed (the home unless the user went into a folder) and its scan
 * with the view last copied, the home; the trash's folder, the scan of its
 * files (its size) and its emptying, whether the Empty button waits for its
 * confirmation, the last message about it, and when the page was last drawn
 * again for a new count; whether the desktop's recent list is kept (read
 * once) and the last message about it (red for a failure).
 */
struct se_storage {
	char home[SE_SCAN_PATH];
	char root[SE_SCAN_PATH];
	struct se_scan scan;
	struct se_scan_view view;
	char trash_path[SE_SCAN_PATH];
	struct se_scan trash_scan;
	struct se_scan_view trash_view;
	int trash_asked;
	struct se_trash trash;
	int confirming;
	char message[SE_MESSAGE];
	int message_bad;
	uint64_t drawn_generation;
	uint64_t drawn_at;
	int recent_known;
	int recent_keep;
	char recent_message[SE_MESSAGE];
	int recent_bad;
};

/*
 * The Sharing page's Remote Login (page-sharing.c): its state
 * as the desktop last told it, whether it was asked for since the page was
 * shown, the request awaited (0 for none), and the last message (red when
 * it tells of a failure).
 */
/* How much the Cloud page keeps of the online accounts (cloud.c). */
#define SE_CLOUD_ACCOUNTS	16U
#define SE_CLOUD_ID		33U
#define SE_CLOUD_ADDRESS	256U
#define SE_CLOUD_NAME		129U

/* The sync daemons the Cloud page follows (mail, calendar, cloud), in the order of an account's uses. */
#define SE_CLOUD_KINDS		3U

/* The most requests to the daemons the page awaits, and how long it says that one failed. */
#define SE_CLOUD_SENT		8U
#define SE_CLOUD_FAILED_MS	5000U

/* How an account's sync line is drawn (se_cloud_sync_line). */
#define SE_CLOUD_LINE_NONE	0
#define SE_CLOUD_LINE_PLAIN	1
#define SE_CLOUD_LINE_BAD	2

/* The most accounts whose copies are left behind that the page shows, and the most bytes of the names of copies made. */
#define SE_CLOUD_ORPHANS	8U
#define SE_CLOUD_KEPT		512U

/* The most bytes of a "leave the copy" token of an account's directory. */
#define SE_CLOUD_TOKEN		65U

/* What a removal under way takes away: an account, one use of it, or copies no account uses any more. */
enum se_cloud_leave_mode {
	SE_CLOUD_LEAVE_REMOVE,
	SE_CLOUD_LEAVE_OFF,
	SE_CLOUD_LEAVE_ERASE
};

/* Where a removal under way is (cloud-leave.c). */
enum se_cloud_leave_state {
	SE_CLOUD_LEAVE_NONE,
	SE_CLOUD_LEAVE_CHECK,
	SE_CLOUD_LEAVE_CHOOSE,
	SE_CLOUD_LEAVE_HOLD,
	SE_CLOUD_LEAVE_RECOUNT,
	SE_CLOUD_LEAVE_KEEP,
	SE_CLOUD_LEAVE_FORGET,
	SE_CLOUD_LEAVE_ACCOUNT,
	SE_CLOUD_LEAVE_VERIFY,
	SE_CLOUD_LEAVE_STAY,
	SE_CLOUD_LEAVE_FAILED,
	SE_CLOUD_LEAVE_DONE
};

/* Where the list of the online accounts is. */
enum se_cloud_listing {
	SE_CLOUD_NOT_OPENED,
	SE_CLOUD_UNSUPPORTED,
	SE_CLOUD_READING,
	SE_CLOUD_LISTED,
	SE_CLOUD_UNREADABLE
};

/* The step of the Cloud page's popup (cloud-dialog.c). */
enum se_cloud_step {
	SE_CLOUD_STEP_NONE,
	SE_CLOUD_STEP_USES,
	SE_CLOUD_STEP_WAIT,
	SE_CLOUD_STEP_ADMIN,
	SE_CLOUD_STEP_POLICY,
	SE_CLOUD_STEP_PASSWORD,
	SE_CLOUD_STEP_RESULT,
	SE_CLOUD_STEP_DETAILS,
	SE_CLOUD_STEP_CONFIRM,
	SE_CLOUD_STEP_MORE
};

/* The most bytes of a sign-in's page (and its end), and of a service's code. */
#define SE_CLOUD_URL		16385U
#define SE_CLOUD_DETAIL		128U

/*
 * The Cloud page's popup: its step, the service and the account it is for
 * (no identity: a new one), its address and the uses asked, the sign-in,
 * the list after it and the removal that wait (0: none), when the sign-in
 * started, until when a link says Copied (0: it does not), the sign-in's
 * page and the administrator's, and the service's code of a refusal.
 */
struct se_cloud_popup {
	unsigned step;
	unsigned service;
	char id[SE_CLOUD_ID];
	char address[SE_CLOUD_ADDRESS];
	unsigned uses;
	uint32_t request;
	uint32_t listing;
	uint32_t removing;
	uint64_t started;
	uint64_t copied;
	char url[SE_CLOUD_URL];
	char admin_url[SE_CLOUD_URL];
	char detail[SE_CLOUD_DETAIL];
};

/*
 * One online account as the Cloud page shows it: what the system last
 * listed, and the change of its uses that waits for an answer (request 0:
 * none) with the uses asked, or what the last change ended with when it
 * failed (note 0: nothing to say); and until when the card says that a
 * request to the sync daemons failed (0: it does not).
 */
struct se_cloud_account {
	char id[SE_CLOUD_ID];
	char address[SE_CLOUD_ADDRESS];
	char name[SE_CLOUD_NAME];
	unsigned service;
	unsigned uses;
	unsigned offered;
	unsigned state;
	int64_t used;
	uint32_t request;
	unsigned wanted;
	unsigned note;
	uint64_t failed_until;
};

/* One request to a sync daemon that is awaited: its number and the account it is for. */
struct se_cloud_sent {
	uint32_t request;
	char id[SE_CLOUD_ID];
};

/*
 * What the Cloud page follows of the sync daemons (cloud-sync.c): the watcher of
 * the daemons installed (NULL before the page is first shown, and where none
 * is installed or it cannot be opened), which uses have their daemon (bits
 * by use), the use of each slot of the watcher, each use's last status (not
 * running until a daemon answers) and the requests awaited, the oldest
 * overwritten.
 */
struct se_cloud_sync {
	struct ol_watch *watch;
	unsigned opened;
	unsigned installed;
	unsigned count;
	unsigned parts[SE_CLOUD_KINDS];
	struct ol_status status[SE_CLOUD_KINDS];
	struct se_cloud_sent sent[SE_CLOUD_SENT];
	unsigned next;
};

/*
 * What one sync daemon answered about the items of an account that have not
 * reached the service: its error (0: none), how far it counted, the "leave
 * the copy" token it read, and how many items can be copied, how many are
 * lost, and the bytes of the copies.
 */
struct se_cloud_count {
	int error;
	int64_t through;
	char stay[SE_CLOUD_TOKEN];
	uint64_t copy;
	uint64_t lost;
	uint64_t bytes;
};

/*
 * A removal under way (cloud-leave.c): where it is, what it takes away, the
 * daemons asked (bits by use) and the use turned off (0: the account), the
 * account, the answers awaited, what each daemon counted, what the popup
 * last showed, what the user chose, the daemons holding and marked, the
 * names of the copies made, when to give up or ask again, and the request
 * of the account service awaited.
 */
struct se_cloud_leave {
	unsigned state;
	unsigned mode;
	unsigned parts;
	unsigned use;
	unsigned service;
	char id[SE_CLOUD_ID];
	char address[SE_CLOUD_ADDRESS];
	unsigned waiting;
	uint32_t request[SE_CLOUD_KINDS];
	struct se_cloud_count counts[SE_CLOUD_KINDS];
	uint64_t shown_copy;
	uint64_t shown_lost;
	int with_copy;
	int copied;
	int after_busy;
	int leaving;
	unsigned held;
	unsigned forgot;
	char kept[SE_CLOUD_KEPT];
	uint64_t deadline;
	uint64_t busy_until;
	uint64_t retry;
	uint64_t alarm;
	uint32_t accounts;
};

/*
 * The files that could not be synced (cloud-files.c): at most so many are
 * kept, the bytes of a row's key, the requests awaiting their answers and
 * the controls of the last frame remembered.
 */
#define SE_CLOUD_FILES_MAX	10000U
#define SE_CLOUD_FILE_KEY	32U
#define SE_CLOUD_FILES_SENT	16U
#define SE_CLOUD_FILES_HITS	256U

/* The Cloud page's control that opens the files view, and the first control of the view itself. */
#define SE_CLOUD_FILES_SHOW	320
#define SE_CLOUD_FILES_FIRST	20000

/* What may be done with such a file (bits). */
#define SE_CLOUD_CAN_RETRY	1U
#define SE_CLOUD_CAN_RENAME	2U
#define SE_CLOUD_CAN_MOVE	4U
#define SE_CLOUD_CAN_DISCARD	8U
#define SE_CLOUD_CAN_OPEN	16U

/* The controls of the files view, in the order a row's stand in. */
enum se_cloud_file_part {
	SE_CLOUD_FILE_NONE,
	SE_CLOUD_FILE_BACK,
	SE_CLOUD_FILE_ALL,
	SE_CLOUD_FILE_OPEN_MOVED,
	SE_CLOUD_FILE_HEAD,
	SE_CLOUD_FILE_BUTTON,
	SE_CLOUD_FILE_AGAIN,
	SE_CLOUD_FILE_RENAME,
	SE_CLOUD_FILE_MOVE,
	SE_CLOUD_FILE_DISCARD,
	SE_CLOUD_FILE_OPEN,
	SE_CLOUD_FILE_COPY
};

/*
 * One file that could not be synced, as its daemon tells it: its account and
 * key (by which every request names it), its name ("" when not known) and
 * place, the path of its folder on this machine ("" when there is none),
 * what it waits behind, the service's detail lines, the reason and
 * next step (English keys for kl_tr), whether it is tried again by itself,
 * its size and the date of the version at the service (0: none), how many
 * items the row stands for and how many wait for it, and what may be done.
 */
struct se_cloud_file {
	char account[SE_CLOUD_ID];
	char key[SE_CLOUD_FILE_KEY];
	char *name;
	char *place;
	char *folder;
	char *behind;
	char *detail;
	const char *reason;
	const char *next;
	int64_t size;
	int64_t old;
	uint32_t count;
	uint32_t holding;
	unsigned trying;
	unsigned can;
	unsigned automatic;
	unsigned renaming;
	unsigned in_use;
};

/* A control of the files view: which one, and of which row (by account and key). */
struct se_cloud_file_target {
	unsigned part;
	char account[SE_CLOUD_ID];
	char key[SE_CLOUD_FILE_KEY];
};

/* A request about files awaiting its answer: its number, its operation, and the row ("" for all of the account). */
struct se_cloud_files_sent {
	uint32_t request;
	unsigned op;
	char account[SE_CLOUD_ID];
	char key[SE_CLOUD_FILE_KEY];
};

/*
 * The files that could not be synced (cloud-files.c, page-cloud-files.c):
 * whether their view is shown, whether a list has arrived, and whether it
 * is out of date; the row a popup asks about; the fetch under way (its request, its start, the rows
 * collected) and the list shown (in daemon order, and the order they are
 * drawn in, those the user must act on first); the daemons' total; the row
 * opened, the keyboard's control, the controls of the last frame, whether
 * the keyboard's control is to be scrolled into view; the requests
 * awaiting answers, the last refusal and the folder files were moved to;
 * and the layout of the last frame, by which a refresh keeps the scroll.
 */
struct se_cloud_files {
	unsigned view;
	unsigned loaded;
	unsigned stale;
	unsigned fetching;
	unsigned full;
	uint32_t request;
	uint64_t started;
	uint64_t page_asked;
	struct se_cloud_file *next;
	size_t next_count;
	size_t next_room;
	struct se_cloud_file *rows;
	size_t count;
	size_t *order;
	size_t automatic_from;
	size_t total;
	size_t next_total;
	struct se_cloud_file_target open;
	struct se_cloud_file_target focus;
	struct se_cloud_file_target asked;
	struct se_cloud_file_target hits[SE_CLOUD_FILES_HITS];
	unsigned hit_count;
	int reveal;
	struct se_cloud_files_sent sent[SE_CLOUD_FILES_SENT];
	char failed_account[SE_CLOUD_ID];
	char failed_key[SE_CLOUD_FILE_KEY];
	const char *failed;
	char moved[256];
	int width;
	int list_top;
	int open_height;
};

/* Copies of an account that is no longer listed: its identity, its address as its directory records it, and the daemons that keep copies. */
struct se_cloud_orphan {
	char id[SE_CLOUD_ID];
	char address[SE_CLOUD_ADDRESS];
	unsigned parts;
};

/*
 * The Cloud page's online accounts (cloud.c): the connection (opened when
 * the page is first shown, NULL before and where it cannot be), the
 * accounts listed, the services that can be added (bits 1 << service), the
 * list asked for (0: none), the popup's state, the control the keyboard is
 * on (0: none) and the sync daemons followed.
 */
struct se_cloud {
	struct kl_online_accounts *handle;
	unsigned listing;
	struct se_cloud_account accounts[SE_CLOUD_ACCOUNTS];
	unsigned count;
	unsigned services;
	uint32_t list_request;
	struct se_cloud_popup popup;
	unsigned adding;	/* the service whose popup opens once the list is in (0: none) */
	int focus;
	struct se_cloud_sync sync;
	struct se_cloud_leave leave;
	struct se_cloud_orphan orphans[SE_CLOUD_ORPHANS];
	unsigned orphan_count;
	struct se_cloud_files files;
};

struct se_sharing {
	struct kl_sharing_state state;
	int asked;
	uint32_t request;
	char message[SE_MESSAGE];
	int message_bad;
};

/*
 * The Remote Desktop page (page-remote-desktop.c): rdpd service state,
 * toggle request, and session user NTLM registration form.
 */
struct se_remote_desktop {
	struct kl_rdp_state state;
	int asked;
	uint32_t request;
	uint32_t user_request;
	struct kl_field password;
	int focused;
	char message[SE_MESSAGE];
	int message_bad;
	char user_message[SE_MESSAGE];
	int user_message_bad;
};

/*
 * The Display page (page-display.c): the displays and the mode
 * the desktop last told, the draft the page edits (the places and the mode
 * the user arranged, apart from the desktop's until Apply), whether the
 * draft differs, a card being dragged (its index, the pointer's offset in
 * it in the plane's units), the plane's mapping onto the arrangement's box
 * in the last frame (arrange.h), the light's slider (its rectangle, being
 * dragged, the light shown and when it was last sent), the requests
 * awaited (0 for none; a display turned off or on too), the
 * last answer (red for a failure), and whether the first snapshot was
 * taken.  Each display's angle, at its index: whether the
 * desktop told it, the angle chosen, the angles it may take now and why
 * not; and the angle's request awaited.  Each display's resolution, at
 * its index: whether the desktop told it, the modes it offers, its trial
 * (KL_DISPLAY_RESOLUTION_*) and why none can be chosen now; the page's own
 * change of a resolution: the set or reset awaited and its verb, the keep
 * or revert awaited, the display tried (its key, the mode shown before and
 * the one tried), whether the popup of the trial is open (and the seconds
 * it says), whether the popup went before the trial began (the trial is
 * put back as soon as it begins), the seconds the card says of a trial it
 * did not begin, and the resolution's last answer (red for a failure).
 */
struct se_display {
	struct kl_display displays[KL_DISPLAYS_MAX];
	size_t count;
	unsigned mode;
	struct kl_display draft[KL_DISPLAYS_MAX];
	unsigned draft_mode;
	unsigned edited;
	int dragging;
	int drag_index;
	int32_t grab_x;
	int32_t grab_y;
	struct se_arrange_view view;
	struct kl_rect slider;
	int light_dragging;
	unsigned light;
	uint64_t light_sent_ms;
	uint32_t request;
	uint32_t light_request;
	uint32_t shown_request;
	unsigned rotation_told[KL_DISPLAYS_MAX];
	unsigned rotation[KL_DISPLAYS_MAX];
	unsigned rotation_mask[KL_DISPLAYS_MAX];
	unsigned rotation_why[KL_DISPLAYS_MAX];
	uint32_t rotation_request;
	char rotation_asked_key[KL_DISPLAY_KEY_MAX];
	unsigned rotation_asked;
	int rotation_shown;
	unsigned resolution_told[KL_DISPLAYS_MAX];
	struct kl_display_mode modes[KL_DISPLAYS_MAX][KL_DISPLAY_MODES_MAX];
	unsigned mode_count[KL_DISPLAYS_MAX];
	unsigned resolution_state[KL_DISPLAYS_MAX];
	unsigned resolution_why[KL_DISPLAYS_MAX];
	uint32_t resolution_request;
	unsigned resolution_verb;
	uint32_t trial_request;
	unsigned trial_verb;
	char trial_key[KL_DISPLAY_KEY_MAX];
	struct kl_display_mode trial_from;
	struct kl_display_mode trial_to;
	int trial_shown;
	unsigned trial_seconds;
	int trial_dropped;
	unsigned card_seconds;
	char resolution_message[SE_MESSAGE];
	int resolution_bad;
	unsigned scale_told[KL_DISPLAYS_MAX];
	struct kl_display_scale scale[KL_DISPLAYS_MAX];
	uint32_t scale_request;
	char scale_asked_key[KL_DISPLAY_KEY_MAX];
	unsigned scale_asked;
	int scale_shown;
	char scale_message[SE_MESSAGE];
	int scale_bad;
	char message[SE_MESSAGE];
	int message_bad;
	int taken;
	struct kl_network_display network_displays[KL_NETWORK_DISPLAYS_MAX];
	size_t network_count;
	int netdisp_confirm_open;
	size_t netdisp_confirm_index;
	uint32_t netdisp_request;
};

/* The Printers page's fields: the address, the port, the path or queue; an edit's name and path or queue. */
#define SE_PRINTER_FIELDS	3
#define SE_PRINTER_EDIT_FIELDS	2

/*
 * The Printers page: the protocol chosen for an addition
 * (KL_PRINTER_IPP or _LPD, 0 for IPP), the fields, the printer being
 * edited (0 for none) and its fields, the field with the
 * keyboard (0 to 2 the addition's, 3 and 4 the edit's) and whether one has
 * it, the request asked (0 for none) and its kind, and the last answer
 * (red for a failure).
 */
struct se_printers {
	unsigned protocol;
	struct kl_field fields[SE_PRINTER_FIELDS];
	uint32_t editing;
	struct kl_field edit_fields[SE_PRINTER_EDIT_FIELDS];
	int focus;
	int typing;
	uint32_t request;
	char doing[16];
	char message[SE_MESSAGE];
	int message_bad;
};

/*
 * The Bluetooth page: whether its state was logged once (the log says it even
 * when no change comes), whether the desktop was told to watch, when the scan
 * was last asked (0: not scanning), the devices as last drawn (the clicks
 * name them by their place), the request asked (0 for none) and its kind, and
 * the last answer (red for a failure).  The phone's switch ("Use as phone"):
 * whether its link is watched, the link as last told (phone_known 0 before),
 * and the switch under way: the step (SE_PHONE_STEP_*), on or off, the
 * phone's address, and the link_set asked (0 for none).
 */
struct se_bluetooth {
	int state_logged;
	int watching;
	uint64_t scan_at;
	struct kl_bluetooth_device drawn[KL_BLUETOOTH_DEVICES_MAX];
	size_t drawn_count;
	uint32_t request;
	char doing[16];
	char message[SE_MESSAGE];
	int message_bad;
	int phone_watching;
	struct kl_phone_link phone_link;
	int phone_known;
	unsigned phone_step;
	int phone_on;
	char phone_address[KL_BLUETOOTH_ADDRESS_MAX];
	uint32_t phone_request;
};

/* The steps of the phone's switch: none, the pairing as the user's phone, its link_set. */
#define SE_PHONE_STEP_NONE	0U
#define SE_PHONE_STEP_PAIR	1U
#define SE_PHONE_STEP_LINK	2U

/*
 * The Languages page's system language: the language of the
 * login screen as /etc/keiland/language holds it (whether it was read, and
 * -1 not set, else 0 English, 1 Japanese), the one an administrator chose
 * to set (the system's when it is read), their password, whether the
 * field has the keyboard, the change asked
 * (its request, 0 for none), and the last message (red for a failure).
 */
struct se_languages {
	int system_read;
	int system;
	int chosen;
	struct kl_process *proc;
	char answer[64];
	int asked;
	uint32_t request;
	/*
	 * The reading of the computer asked after a change was made (0
	 * for none) and the change's request it reports, so that the change's
	 * log line carries the language read after it.
	 */
	uint32_t reload_request;
	uint32_t reload_for;
	char message[SE_MESSAGE];
	int message_bad;
};

/*
 * The Time zone card's state (page-date-time.c), shared by the Date & Time
 * page and the Welcome's step: whether the card was initialized (or a
 * desktop answer was copied), whether the user has picked a zone row yet,
 * the name the desktop reported ("" when none), the region whose zones are
 * listed, the zone an administrator chose (its index in se_timezone_zones,
 * -1 for none), the admin action's process while a change is under way
 * with the answer line it wrote, and the last message (red for a failure).
 */
struct se_timezone {
	int loaded;
	int picked;
	char now[SE_TIMEZONE_NAME_MAX + 1];
	int region;
	int chosen;
	struct kl_process *proc;
	char answer[128];
	char message[SE_MESSAGE];
	int message_bad;
};

/*
 * Whose fields have the Users page's keyboard: none of the page's (the
 * password is changed in the popup, page-users-password.c),
 * or the administration's.
 */
#define SE_USERS_KEYBOARD_PASSWORD	0
#define SE_USERS_KEYBOARD_ADMIN		1

/* The most users the Users page lists. */
#define SE_USERS_LIST_MAX	64

/*
 * One user of the list: the name, the full name, whether the
 * user is an administrator (a member of wheel), may control Wi-Fi (a
 * member of network), and whether it is the user Settings runs as.
 */
struct se_user_row {
	char name[64];
	char full_name[128];
	int admin;
	int network;
	int self;
	/* The user the computer signs in by itself when it starts. */
	int automatic;
};

/*
 * The administrator's changes of the Users page (page-users-admin.c): none chosen, adding a user, resetting the chosen
 * user's password, removing the chosen user, turning the chosen user's
 * administrator or Wi-Fi membership on or off, and turning the chosen user's
 * automatic sign-in on or off.
 */
enum se_admin_mode {
	SE_ADMIN_NONE,
	SE_ADMIN_ADD,
	SE_ADMIN_RESET,
	SE_ADMIN_REMOVE,
	SE_ADMIN_WHEEL,
	SE_ADMIN_NETWORK,
	SE_ADMIN_AUTOMATIC
};

/* The administration's fields: the new user's name and full name, a new password, the new user's PIN, and the administrator's own password. */
#define SE_ADMIN_FIELDS		5
#define SE_ADMIN_NAME		0
#define SE_ADMIN_FULL_NAME	1
#define SE_ADMIN_PASSWORD	2
#define SE_ADMIN_PIN		3
#define SE_ADMIN_YOURS		4

/*
 * The Users page (page-users.c): the account as the passwd
 * database has it (read once: read).  The change of the password and of
 * the sign-in methods are popups (struct se_password).
 *
 * The administration: the user chosen in the list (its row
 * plus one, 0 for none), whose fields have the keyboard
 * (SE_USERS_KEYBOARD_*), the change being made, its fields (wiped when it
 * is asked or cancelled) and the one with the keyboard, its switch (the
 * new user an administrator; the home removed with the user), the change
 * asked and its request's number, and the last answer (bad when it
 * failed).
 *
 * The PIN and the security keys have their own page (struct
 * se_keys).
 */
struct se_users {
	int read;
	char name[64];
	char full_name[128];
	char home[256];
	int self_admin;
	char selected_name[64];
	struct se_user_row rows[SE_USERS_LIST_MAX];
	int row_count;
	int selected;
	int keyboard;
	enum se_admin_mode admin_mode;
	struct kl_field admin_fields[SE_ADMIN_FIELDS];
	int admin_focus;
	int admin_flag;
	int admin_asked;
	uint32_t admin_request;
	char admin_message[SE_MESSAGE];
	int admin_bad;
};

/*
 * The popup (dialog.c): whether it is open, its
 * step's title, place among the steps, text and button, whether Back is
 * offered, its one-line box of text to read or copy, its switches (each
 * with a label and a note, and the one with the keyboard, -1: none), its
 * fields (each with a label, a placeholder, a kind and, for a PIN of
 * digits, the most digits; 0: any text) and the one with the keyboard,
 * the small link, the line of what went wrong, whether it is busy (and
 * with what, and whether Cancel works then), the word of its Cancel when
 * the step names it otherwise (empty: Cancel), whether that button does
 * something else than Cancel (Esc stays Cancel), when it wants to be
 * woken (0: never), when it last had input, and its owner's two
 * functions.  A step has switches or fields, not both.
 */
#define SE_DIALOG_FIELDS	3
#define SE_DIALOG_SWITCHES	3

/* The most bytes of a step's texts, each cut at a character when longer. */
#define SE_DIALOG_TITLE_BYTES	320
#define SE_DIALOG_BODY_BYTES	4096
#define SE_DIALOG_NOTE_BYTES	512
#define SE_DIALOG_ERROR_BYTES	512
#define SE_DIALOG_SHOWN_BYTES	1024
#define SE_DIALOG_BUTTON_BYTES	64
enum se_dialog_action {
	SE_DIALOG_PRIMARY,
	SE_DIALOG_BACK,
	SE_DIALOG_CANCEL,
	SE_DIALOG_LINK,
	SE_DIALOG_IDLE,
	SE_DIALOG_OTHER,
	SE_DIALOG_ALARM,
	SE_DIALOG_CHOICE
};
struct se_dialog {
	int open;
	char title[SE_DIALOG_TITLE_BYTES];
	unsigned step;
	unsigned steps;
	char body[SE_DIALOG_BODY_BYTES];
	char primary[SE_DIALOG_BUTTON_BYTES];
	int can_back;
	char shown[SE_DIALOG_SHOWN_BYTES];
	unsigned switch_count;
	char switch_labels[SE_DIALOG_SWITCHES][SE_DIALOG_BUTTON_BYTES];
	char switch_notes[SE_DIALOG_SWITCHES][SE_DIALOG_BUTTON_BYTES];
	int switched[SE_DIALOG_SWITCHES];
	int switch_focus;
	unsigned field_count;
	char labels[SE_DIALOG_FIELDS][48];
	char placeholders[SE_DIALOG_FIELDS][64];
	unsigned kinds[SE_DIALOG_FIELDS];
	size_t digits[SE_DIALOG_FIELDS];
	struct kl_field fields[SE_DIALOG_FIELDS];
	int focus;
	char link[SE_DIALOG_BUTTON_BYTES];
	char error[SE_DIALOG_ERROR_BYTES];
	int busy;
	int cancellable;
	int final;
	char busy_text[SE_MESSAGE];
	char cancel[SE_DIALOG_BUTTON_BYTES];
	char choice[SE_DIALOG_BUTTON_BYTES];
	char note[SE_DIALOG_NOTE_BYTES];
	int deliberate;
	int button_focus;
	int apart;
	uint64_t alarm_ms;
	uint64_t input_ms;
	void (*act)(struct se_app *app, unsigned action);
	int (*ready)(const struct se_app *app);
};

/*
 * The Users page's popups (page-users-password.c): the change of
 * the password (the current one kept from its step to the one that sends
 * it, wiped then, when the popup closes and when it is left alone) and the
 * change of the sign-in methods (the methods asked for and the one turned
 * on or off); the change asked and its request's number.
 */
enum se_password_flow {
	SE_PASSWORD_FLOW_NONE,
	SE_PASSWORD_FLOW_CHANGE,
	SE_PASSWORD_FLOW_METHODS
};
struct se_password {
	unsigned flow;
	unsigned step;
	struct kl_field current;
	unsigned methods;
	unsigned method;
	int asked;
	uint32_t request;
};

/*
 * The Sign-in page's wizards (page-users-keys.c and
 * page-users-pin.c): the one under way and its step, the account's
 * password kept between the steps that ask it and the one that sends it
 * (wiped then, when the popup closes, and when it is left alone), the new
 * key's name and the key a removal names, the change asked and its
 * request's number, and whether the key waits to be touched; with the
 * keys' own operations (i03): a new PIN kept from its step to the
 * registration that uses it, what the keys there are (asked, its request,
 * known), the part of an addition under way (its first PIN, or the
 * registration), and how many registrations a reset removed; for the PIN
 * card, which change (KL_ACCOUNT_CHANGE_*) was asked, and whether the
 * security chip was refused as not the one used before (kept until a change
 * goes through or the window ends).
 */
enum se_keys_flow {
	SE_KEYS_FLOW_NONE,
	SE_KEYS_FLOW_ADD,
	SE_KEYS_FLOW_REMOVE,
	SE_KEYS_FLOW_PIN_SET,
	SE_KEYS_FLOW_KEY_PIN,
	SE_KEYS_FLOW_RESET,
	SE_KEYS_FLOW_OPTIONS
};
struct se_keys {
	unsigned flow;
	unsigned step;
	struct kl_field password;
	char name[KL_SYSTEM_KEY_LABEL_MAX + 1U];
	char ref[KL_SYSTEM_KEY_REF_MAX + 1U];
	char label[KL_SYSTEM_KEY_LABEL_MAX + 1U];
	int asked;
	uint32_t request;
	int touch;
	struct kl_field pin;
	int info_asked;
	uint32_t info_request;
	int info_known;
	struct kl_system_key_info info;
	int setting_pin;
	unsigned removed;
	unsigned option_pin;
	unsigned option_touch;
	int weaker;
	unsigned change;
	int chip_changed;
};

/*
 * The readings of the computer Settings asks the desktop for (machine.c),
 * one slot a part (About's names, the file systems, the users, the login
 * screen's language, the time zone, and the install state): the request
 * asked and when (0: none asked), when the last one failed (0: it did
 * not), when the part was last copied and its serial then.  wanted has the
 * KL_MACHINE_* parts the pages want known, unsupported has the parts the
 * compositor refused with ENOTSUP so they are not asked again, and
 * filesystems_ms when Home or Storage last wanted the file systems.
 * recent keeps the last queries' numbers, so that an answer to one a
 * newer query replaced is still recognised as the computer's.
 */
#define SE_MACHINE_PARTS	6
#define SE_MACHINE_RECENT	8
struct se_machine {
	uint32_t asked[SE_MACHINE_PARTS];
	uint64_t asked_ms[SE_MACHINE_PARTS];
	uint64_t failed_ms[SE_MACHINE_PARTS];
	uint64_t copied_ms[SE_MACHINE_PARTS];
	uint32_t serials[SE_MACHINE_PARTS];
	unsigned wanted;
	unsigned unsupported;
	uint64_t filesystems_ms;
	uint32_t recent[SE_MACHINE_RECENT];
	unsigned recent_next;
};

/*
 * What About shows of the machine: the system's names as the desktop read
 * them (machine.c), the graphics device and the screen as the
 * window learned them, and the memory as the monitor tells it.  An empty text is a value that could not be read, and the
 * row is not shown; system is the version's name of /etc/os-release
 * (PRETTY_NAME), shown as the operating system, which is
 * the build's name of the system (ZEDBSD_OS_NAME) when it is empty.
 */
struct se_about {
	char system[128];
	char kernel[160];
	char machine[80];
	char processor[64];
	char host[64];
	char graphics[128];
	char display[64];
	unsigned cores;
	int memory_known;
	uint64_t memory_total;
	uint64_t memory_free;
};

/*
 * The actions of the menus and the keys, carried out by se_ui_action.
 * Going to a page is SE_ACTION_PAGE_FIRST plus the page's ID.
 */
enum se_action {
	SE_ACTION_NONE,
	SE_ACTION_CLOSE_WINDOW,
	SE_ACTION_QUIT,
	SE_ACTION_BACK,
	SE_ACTION_FORWARD,
	SE_ACTION_HOME,
	SE_ACTION_SHOW_SIDEBAR,
	SE_ACTION_MINIMIZE,
	SE_ACTION_ZOOM,
	SE_ACTION_ABOUT,
	SE_ACTION_FIND,
	SE_ACTION_PAGE_FIRST = 100
};

/*
 * What the interface asks of the window, which the main loop carries out
 * once.
 */
enum se_request {
	SE_REQUEST_NONE,
	SE_REQUEST_CLOSE,
	SE_REQUEST_MINIMIZE,
	SE_REQUEST_ZOOM,
	SE_REQUEST_INSTALL
};

/*
 * The controls of the window's titlebar (the CONTROLS presentation,
 * drawn by the compositor): their IDs in the model titlebar.c gives the compositor.
 */
enum se_control {
	SE_CONTROL_NONE,
	SE_CONTROL_BACK,
	SE_CONTROL_FORWARD,
	SE_CONTROL_HOME,
	SE_CONTROL_PATH,
	SE_CONTROL_SEARCH,
	SE_CONTROL_SIDEBAR
};

/*
 * What the titlebar shows of the window's state: whether the history can
 * go back and forward, the parts of the breadcrumb, the search's query,
 * and whether the list of pages is shown.  focus_serial moves each time
 * the window asks for the search field to have the keyboard (Ctrl+F);
 * titlebar.c gives it the keyboard when the serial differs from the one
 * it last sent.  titlebar.c sends the state to the compositor when it differs
 * from what the titlebar shows.
 */
struct se_titlebar_state {
	int can_back;
	int can_forward;
	int part_count;
	char parts[SE_CRUMBS][SE_TITLEBAR_PART];
	char query[SE_TITLEBAR_TEXT];
	unsigned focus_serial;
	int sidebar;
};

/*
 * What the titlebar tells the window.
 */
enum se_titlebar_kind {
	SE_TITLEBAR_ACTIVATED,
	SE_TITLEBAR_CHANGED,
	SE_TITLEBAR_DONE
};

/*
 * One thing done with the titlebar: a control chosen (with the
 * breadcrumb's part for the breadcrumb), a text control's text as typed,
 * or its editing ended, with its text.
 */
struct se_titlebar_event {
	unsigned kind;
	uint32_t id;
	uint32_t detail;
	char text[SE_TITLEBAR_TEXT];
};

/*
 * What the menus show of the window's state: the history's steps, the
 * list of pages shown, and the page shown (checked in the Go menu).
 */
struct se_menu_state {
	int can_back;
	int can_forward;
	int sidebar;
	unsigned page;
};

/* The bytes of a search's query with its NUL, and how many results it lists at most. */
#define SE_SEARCH_QUERY		128U
#define SE_SEARCH_RESULTS	48U

/*
 * One thing a search found: a page, or one setting on a page (setting is
 * then its name, NULL for the page itself).
 */
struct se_search_result {
	unsigned page;
	const char *setting;
};

/*
 * The search of the titlebar (search.c): the query as typed,
 * and what it found.
 *
 * While the query has a word in it (active), the page pane shows the
 * results in place of the page, which stays the history's step; ending the
 * search (Esc, a result or a page chosen) shows the page again.  The
 * results point into the tables of pages and of settings, which live for
 * the whole run.  focus_serial moves when the field is to have the
 * keyboard (see se_titlebar_state).
 */
struct se_search {
	char query[SE_SEARCH_QUERY];
	int active;
	struct se_search_result results[SE_SEARCH_RESULTS];
	unsigned count;
	unsigned focus_serial;

	/*
	 * The result the keys have chosen: the first of a new list,
	 * moved by Up and Down, and opened by Enter.  reveal asks the next frame
	 * to scroll it into sight after the keys moved it.
	 */
	unsigned chosen;
	int reveal;
};

/*
 * How many pictures the Wallpaper page offers at most (the default, 8 of the
 * user's own and 15 shipped), and the bytes of a path.
 */
#define SE_WALLPAPERS		24U
#define SE_PATH			256U

/* How many file systems the Storage page shows. */
#define SE_VOLUMES		6U

/*
 * One picture the Wallpaper page offers: its file, the name shown (the
 * file's name without its ending, a space for each hyphen), and a small copy
 * for its tile (empty until the page is first shown, or when the file cannot
 * be read).
 *
 * pending is 1 from the moment the page lists the picture until the
 * loader's small copy is taken: the tile shows a quiet
 * stand-in meanwhile.  read is 1 once a small copy is in thumbnail.
 */
struct se_wallpaper {
	char path[SE_PATH];
	char name[64];
	struct kl_image thumbnail;
	int read;
	int pending;
};

/*
 * The thread that reads the pictures' small copies away from the window's
 * thread (seven pictures of 6 MB each held the first frame of the
 * Wallpaper page for about ten seconds on a USB disk).
 *
 * The window's thread fills count and paths before the thread starts and
 * does not change them while it runs; the thread reads only those.  Under
 * lock, the thread fills images[i], errors[i] and milliseconds[i] and then
 * sets done[i]; it looks at stopping between pictures and ends early when
 * it is set.  taken[] and taken_count are the window's thread's alone: a
 * picture whose small copy has moved to the page.  running is 1 while the
 * thread has to be joined; the lock exists while running is 1.
 */
struct se_look_loader {
	struct kl_thread *thread;
	struct kl_mutex lock;
	int running;
	int stopping;
	unsigned count;
	char paths[SE_WALLPAPERS][SE_PATH];
	struct kl_image images[SE_WALLPAPERS];
	int errors[SE_WALLPAPERS];
	long milliseconds[SE_WALLPAPERS];
	int done[SE_WALLPAPERS];
	int taken[SE_WALLPAPERS];
	unsigned taken_count;
};

/*
 * One file system the Storage page shows: where it is mounted and its
 * sizes in bytes.
 */
struct se_volume {
	char path[64];
	uint64_t total;
	uint64_t available;
	uint64_t used;
};

/*
 * The places of se_look.sliders: the input pages' sliders, each at its
 * control less the first one's (the places of the pages' other controls
 * stay unused).
 */
#define SE_INPUT_SLIDERS	17

/*
 * The desktop's look and settings as Settings shows them
 * (look.c).
 *
 * settings are the desktop's settings (libkeiland's kl_settings;
 * NULL, with open_error, without memory), and writable says the
 * compositor's can be changed here (Keiland's extension); a change made
 * elsewhere comes to a watch.  opacity
 * is the windows' opacity shown (a drag moves it before it is written),
 * and so are a mouse's and the touch pads' speed (percent), acceleration
 * (0 none to 3 strong) and natural scrolling and the
 * keyboards' repeat (keys a second, milliseconds before it starts);
 * accent is the accent colour chosen (KL_ACCENT_*);
 * wallpaper is the settings' picture (empty for the default).  The
 * pictures are found and read when the Wallpaper page is first shown; the
 * default's (the session's --wallpaper) is wallpapers[0] when it exists.
 * The sliders' rectangles are the last frame's, for a drag (slider for
 * the opacity, sliders[] for the input pages' by their controls).  The volumes are
 * read when the Storage page is shown.  loader reads the pictures' small
 * copies while the page is already shown.
 */
struct se_look {
	struct kl_settings *settings;
	int open_error;
	int writable;
	int opacity;
	int mouse_speed;
	int mouse_acceleration;
	int mouse_natural;
	int touchpad_speed;
	int touchpad_acceleration;
	int touchpad_natural;
	int touchpad_scroll_speed;
	int repeat_rate;
	int repeat_delay;
	int swap_ctrl_caps;
	int swap_alt_super;
	int keyboard_layout;
	int ime_method;
	int ui_language;
	int dark;
	int accent;
	int frosted;
	/* The look chosen for the next sign-in: 0 glass, 1 solid. */
	int solid;
	/* The minutes without input before a sleep, on the adapter and on battery (0 never). */
	int sleep_ac;
	int sleep_battery;
	/* The minutes without input before the screen locks (0 never). */
	int lock_minutes;
	int dragging;
	struct kl_rect slider;
	struct kl_rect sliders[SE_INPUT_SLIDERS];
	char wallpaper[SE_PATH];
	struct se_wallpaper wallpapers[SE_WALLPAPERS];
	unsigned wallpaper_count;
	int has_default;
	int scanned;
	struct se_look_loader loader;
	/* The file chooser of a picture of the user's own, while it is open; NULL otherwise. */
	struct kl_file_chooser *chooser;
	struct se_volume volumes[SE_VOLUMES];
	unsigned volume_count;
	char message[SE_MESSAGE];
	int message_bad;
};

/*
 * The sound's volume as the Sound page shows and sets it (sound.c): live when the desktop offers the sound (Keiland's system
 * extension), what the compositor last reported of the sound service, the
 * volume and mute shown (the service's, or the one being set), a drag in
 * progress, a volume held back (at most one every 50 milliseconds while
 * dragging, as the system bar does; the feedback sound plays only when a
 * change is final), and the slider's place in the last frame.
 */
struct se_sound {
	int live;
	struct kl_audio_state state;
	struct kl_audio_device devices[KL_AUDIO_DEVICES_MAX];
	size_t device_count;
	uint32_t output_id;
	uint32_t input_id;
	uint32_t route_request;
	int route_pending;
	struct kl_audio_format_info formats[KL_AUDIO_FORMATS_MAX];
	size_t format_count;
	struct kl_audio_format_info active_format;
	uint32_t format_request;
	int format_pending;
	int value;
	int muted;
	int dragging;
	int send_waiting;
	uint64_t sent_at;
	struct kl_rect slider;
};

/*
 * The panes' scrolling by a touch pad's two fingers or a finger on the
 * screen, and its flight after they lift: whether the touch pad's fingers
 * hold a pane, the pane (SE_KINETIC_*) the scroller has, and whether it
 * flies.  libkeiland's scroller does the rest, as for every program: the
 * flight's slowing and the way back.  past is how far past an end the pane
 * shows (below 0 past its top), which its own scroll never is; started and
 * from are when and where a flight began, for its line in the log.  device
 * and motion find a finger's speed when it lifts, made at the first finger.
 */
#define SE_KINETIC_NONE		0
#define SE_KINETIC_PAGE		1
#define SE_KINETIC_SIDEBAR	2

struct se_kinetic {
	int holding;
	int pane;
	int flying;
	int past;
	uint64_t started;
	int from;
	struct kl_scroller *scroller;
	struct kl_motion_device *device;
	struct kl_motion *motion;
};

/*
 * A finger on the touch screen held on a pane (se_kinetic's), which a drag
 * of it scrolls: where it touched, and whether it has moved far enough to be
 * a scroll rather than a tap.  held is 0 when no finger is down (or the
 * finger is on a control it drags instead, which is then at drag_x, drag_y:
 * the finger's place without its trembling).
 */
struct se_touch_scroll {
	int held;
	int scrolling;
	double start_x;
	double start_y;
	double drag_x;
	double drag_y;
};

/*
 * The Updates page's state (page-updates.c).
 */
#define SE_UPDATES_IDLE		0U
#define SE_UPDATES_CHECKING	1U
#define SE_UPDATES_UP_TO_DATE	2U
#define SE_UPDATES_AVAILABLE	3U
#define SE_UPDATES_UPGRADING	4U
#define SE_UPDATES_DONE		5U
#define SE_UPDATES_ERROR	6U

struct se_updates {
	int loaded;
	unsigned state;
	char current[64];
	char available[64];
	char status[256];
	char error_line[256];
	struct kl_process *proc;
	unsigned proc_kind;
	char line_buf[512];
	size_t line_len;
	int reboot_required;

	/* What the lines of the check in progress told. */
	struct se_check check;

	/* Whether a warning of the update in progress is kept as the details (the command's error output does not replace it). */
	int warned;
};

/* What About shows: itself, the list of the licenses, or one license. */
#define SE_LICENSES_ABOUT	0U
#define SE_LICENSES_LIST	1U
#define SE_LICENSES_TEXT	2U

/*
 * The licenses view's controls, numbered apart from the Welcome's: About's
 * "Licenses" button, the view's Back, a row of the list (its index added)
 * and a file of the shown license (its index added).
 */
#define SE_LICENSES_OPEN	9100
#define SE_LICENSES_BACK	9101
#define SE_LICENSES_ROW_BASE	10000
#define SE_LICENSES_FILE_BASE	20000

/* One line of the shown text: where it starts in the text and how long it is. */
struct se_license_line {
	size_t start;
	size_t length;
};

/*
 * About's Licenses view (page-licenses.c): which of its three views shows;
 * the roots to read (NULL: the installed ones, set only by the host
 * tests); the readings under way; the list, the row the keys chose and the
 * scrolls kept to come back to; the shown row and file, their text and the
 * lines cut from it; the width it was cut for, how far, and, after a width
 * changed, the place in the text of the line that was at the top, to bring
 * it back.
 */
struct se_licenses {
	unsigned view;
	const char *roots[SE_LICENSE_ROOTS];
	struct se_license_job *list_job;
	struct se_license_job *text_job;
	struct se_license_list list;
	int list_ready;
	int selected;
	int reveal;
	int about_scroll;
	int list_scroll;
	size_t row;
	size_t file;
	struct se_license_text_read text;
	int text_ready;
	struct se_license_line *lines;
	size_t line_count;
	size_t line_room;
	size_t wrap_next;
	size_t wrap_reserve;
	int wrap_width;
	int wrap_done;
	int anchored;
	size_t anchor;
	int anchor_offset;
	int body_top;
	int line_height;
};

/* The rows of the Default Apps page. */
#define SE_APPS_KINDS		6

/*
 * One row of Default Apps as last read: the applications its buttons name
 * (its sample type's, and the choice when no list has it), the one in use
 * (-1 none), and whether the row's other types open with another.
 */
struct se_apps_row {
	struct ow_way ways[OW_WAYS + 1];
	int count;
	int current;
	int differs;
};

/*
 * The Default Apps page (page-apps.c): its rows, whether they are read
 * (cleared when the page is left or the window comes forward), whether any
 * type has a choice, and the error of the last change (0 none).
 */
struct se_apps {
	struct se_apps_row rows[SE_APPS_KINDS];
	int loaded;
	int chosen;
	int failed;
};

/*
 * Settings in one window: the page shown and its history, the list's and
 * the page's scroll, what the last frame drew, and what the pointer is
 * doing.
 *
 * One lives for the whole run.
 */
struct se_app {
	/* The fonts, the window's size and scale, the time of the input being handled, and whether a new frame is due. */
	struct kl_text *text;
	int width;
	int height;
	unsigned scale;
	uint64_t now;
	int dirty;

	/* Whether the window is glass (its ground clear, the panes on the compositor's glass), and has the focus. */
	int glass;
	int focused;

	/* Whether the list of pages is shown. */
	int show_sidebar;

	/* The page shown, and the history of pages: its steps and the one shown. */
	unsigned page;
	unsigned history[SE_HISTORY];
	int history_count;
	int history_index;

	/* How far the page and the list are scrolled, and how tall their content was in the last frame (pixels). */
	int page_scroll;
	int page_extent;
	int sidebar_scroll;
	int sidebar_extent;

	/* Whether the list is to scroll the page shown into sight at the next frame (after the page changed). */
	int reveal;

	/* A finger held on a pane, which a drag of it scrolls. */
	struct se_touch_scroll touch;

	/* A touch pad's scrolling, which flies on after the fingers lift. */
	struct se_kinetic kinetic;

	/*
	 * A change of the lit regions alone: the frame needs drawing
	 * only within the hover_pending parts of hover_damage (at most
	 * SE_DAMAGE_PARTS; regions far apart stay apart), which se_ui_draw
	 * draws clipped to each in turn rather than the whole window.  Any
	 * other change (dirty) draws everything.
	 */
	int hover_pending;
	struct kl_rect hover_damage[SE_DAMAGE_PARTS];

	/*
	 * The region lit when the last frame was drawn, and whether the region
	 * under the pointer changed since: a frame draws the
	 * region lit then and the one lit now (se_ui_hover_settle), not the
	 * rows the pointer crossed while the frame before was being drawn.
	 */
	unsigned drawn_hover_kind;
	int drawn_hover_index;
	int hover_moved;

	/*
	 * What the last frame drawn changed: the frame_part_count
	 * parts of frame_parts when it was drawn only within them (the lit
	 * regions), and the window is then shown by those parts alone
	 * (kl_window_present_parts); 0 for a frame drawn whole.
	 */
	unsigned frame_part_count;
	struct kl_rect frame_parts[SE_DAMAGE_PARTS];

	/* The panes of the last frame and its clickable regions. */
	struct se_layout layout;
	struct se_hit hits[SE_HITS];
	int hit_count;

	/*
	 * The page's controls as the log last listed them (a new frame whose
	 * controls moved, came or went lists them again, so that a test can
	 * find them).
	 */
	struct se_hit logged[SE_HITS];
	int logged_count;

	/* The page's control the keyboard is on (its index), and whether there is one (drawn with a ring). */
	int key_control;
	int key_shown;

	/* The region under the pointer (lit), and the one a press started on (a click lands on the same one). */
	unsigned hover_kind;
	int hover_index;
	unsigned press_kind;
	int press_index;

	/* Where the pointer is while a page's control is dragged, down the window (page->drag is given only x). */
	int drag_y;

	/* The minute of the clock last drawn (About shows how long the machine has run). */
	uint64_t minute;

	/* The minute of the time of day the Date & Time page last showed, in minutes since the epoch. */
	time_t wall_minute;

	/* What the window is asked to do (SE_REQUEST_*), taken by the main loop. */
	unsigned request;

	/* What About shows of the machine. */
	struct se_about about;

	/* About's Licenses view (page-licenses.c). */
	struct se_licenses licenses;

	/* The Default Apps page (page-apps.c). */
	struct se_apps apps;

	/* The titlebar's search and what it found. */
	struct se_search search;

	/*
	 * The desktop's system (libkeiland's kl_system; NULL on a
	 * desktop without Keiland's system extension) and what its last
	 * dispatch found changed (KL_SYSTEM_CHANGED_*), for the network and
	 * the sound to follow.
	 */
	struct kl_system *system;
	unsigned system_changed;

	/* The readings of the computer asked of the desktop (machine.c). */
	struct se_machine machine;

	/* The machine's monitor while About is shown (its memory; NULL before About or without one). */
	struct kl_system_monitor *monitor;

	/* What the network pages show and have asked of the daemon. */
	struct se_network network;

	/* The desktop's look and settings. */
	struct se_look look;

	/* The sound's volume. */
	struct se_sound sound;

	/* The Users page's account and password fields. */
	struct se_users users;

	/* The Cloud page's online accounts (cloud.c, page-cloud.c). */
	struct se_cloud cloud;

	struct se_dialog dialog;
	struct se_keys keys;
	struct se_password password;

	/* The Ethernet page's editor of a wired interface. */
	struct se_wired wired;

	/* The Storage page's analysis and Trash. */
	struct se_storage storage;

	/* The Sharing page's Remote Login. */
	struct se_sharing sharing;
	struct se_remote_desktop remote_desktop;
	struct se_display display;

	/* The Printers page. */
	struct se_printers printers;

	/* The Bluetooth page. */
	struct se_bluetooth bluetooth;

	/* The Languages page's system language. */
	struct se_languages languages;

	/* The Time zone card (page-date-time.c). */
	struct se_timezone zone;

	/* The desktop's application and window (for starting admin processes). */
	struct kl_app *kl_app;
	struct kl_window *kl_window;

	/* The Updates page (page-updates.c). */
	struct se_updates updates;

	/*
	 * The Welcome (welcome.c): whether the window shows it, the
	 * step shown, and whether Files is to be opened as the window closes
	 * (its last step), which the main loop carries out; what
	 * went wrong at its end, said over its bar (empty: nothing), whether
	 * welcome.done could not be set (the next Start or Skip closes all the
	 * same), and whether Files could not be opened (Start then only
	 * closes).
	 */
	int welcome;
	int welcome_step;
	int request_files;
	char welcome_message[SE_MESSAGE];
	int welcome_unsaved;
	int welcome_files_failed;

	/*
	 * Install information from the desktop (machine.c) and whether the
	 * Welcome offers "Install to this PC" (media.c; 0 until known or when
	 * not running from install media).
	 */
	struct kl_machine_install install;
	int install_offered;
};

/*
 * The Welcome's controls, numbered apart from the pages' own
 * so that a step showing a page's controls keeps them: Back, Next, Skip,
 * About's "Show Welcome again", and the Welcome step's "Install to this PC".
 */
#define SE_WELCOME_BACK		9000
#define SE_WELCOME_NEXT		9001
#define SE_WELCOME_SKIP		9002
#define SE_ABOUT_WELCOME	9003
#define SE_WELCOME_INSTALL	9004

/* The room for a summary of the language with the system's name filled in (se_named). */
#define SE_SUMMARY_TEXT		256

/* The table of pages (pages.c). */
extern const struct se_page se_pages[SE_PAGES];
const struct se_page *se_page_find(const char *word);
const char *se_named(char *out, size_t size, const char *text);

/* The interface (ui.c). */
void se_ui_init(struct se_app *app, struct kl_text *text, unsigned page);
void se_ui_close(struct se_app *app);
void se_ui_hover_settle(struct se_app *app);
void se_ui_event(struct se_app *app, const struct se_event *event);
void se_ui_action(struct se_app *app, uint32_t action);
void se_ui_tick(struct se_app *app, uint64_t now);
int se_ui_wait(const struct se_app *app, uint64_t now);
void se_ui_draw(struct se_app *app, struct kl_canvas *canvas);
size_t se_ui_panels(struct se_app *app, struct se_panel *panels, size_t capacity);
void se_ui_hit(struct se_app *app, const struct kl_rect *rect, unsigned kind, int index);
void se_ui_go(struct se_app *app, unsigned page);
void se_ui_titlebar_state(struct se_app *app, struct se_titlebar_state *state);
void se_ui_titlebar(struct se_app *app, const struct se_titlebar_event *event);
void se_ui_menu_state(struct se_app *app, struct se_menu_state *state);
int se_ui_lit(const struct se_app *app, unsigned kind, int index);
void se_log(const char *format, ...);

/* The parts pages are built of (widgets.c). */
int se_page_header(struct se_app *app, struct kl_canvas *canvas, const struct se_page *page, int x, int top, int width);
int se_card_begin(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, int height, const char *title, const char *subtitle);
int se_card_height(int rows, int titled);
int se_row_value(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, const char *label, const char *value, int last);
int se_row_value_left(int x, int width);
void se_mark_draw(struct kl_canvas *canvas, int x, int y, unsigned pixels, float opacity);
void se_toggle_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, int on, int enabled, int index);
int se_button_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, const char *label, int primary, int enabled, int index);
void se_wide_button_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, int width, const char *label, unsigned flags, int enabled, int index);
void se_icon_button_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, enum kl_icon icon, int index);
int se_button_width(struct se_app *app, const char *label);
void se_dot_draw(struct kl_canvas *canvas, float cx, float cy, kl_color color);
void se_signal_draw(struct kl_canvas *canvas, float x, float y, int rssi, kl_color color);
void se_bytes_text(uint64_t bytes, char *text, size_t size);

/* The line pictures (glyphs.c). */
void se_glyph_draw(struct kl_canvas *canvas, unsigned glyph, float x, float y, float size, kl_color color);

/* The network pages (page-network.c). */
int se_network_page_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_wifi_page_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_ethernet_page_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_network_press(struct se_app *app, int index);
int se_network_key(struct se_app *app, const struct se_event *event);

/* The desktop's system the network and the sound follow (system.c). */
void se_system_open(struct se_app *app, struct wl_display *display);
void se_system_poll(struct se_app *app);
void se_system_close(struct se_app *app);

/* The network's backend (network.c; the host tests have their own). */
void se_network_open(struct se_app *app);
void se_network_poll(struct se_app *app, uint64_t now);
int se_network_result(struct se_app *app, uint32_t request, int error);
int se_network_wait(struct se_app *app);
void se_network_close(struct se_app *app);
void se_network_wifi(struct se_app *app, int on);
int se_network_wifi_on(const struct se_network *network);
void se_network_join(struct se_app *app, const char *ssid);
void se_network_join_key(struct se_app *app, const char *ssid, const char *key);
void se_network_disconnect(struct se_app *app);
int se_network_configure_wired(struct se_app *app, const struct kl_network_wired_config *config);
void se_wired_edit(struct se_app *app, const struct kl_network_link *link);
void se_storage_analyze(struct se_app *app, const char *root);
int se_sharing_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_cloud_open(struct se_app *app);
void se_cloud_poll(struct se_app *app);
void se_cloud_close(struct se_app *app);
unsigned se_cloud_add_word(const char *request);	/* the service of "cloud add SERVICE"; 0: not such a request */
void se_cloud_add_show(struct se_app *app, unsigned service);
void se_cloud_set_use(struct se_app *app, unsigned index, unsigned use);
void se_cloud_sync_open(struct se_app *app);
void se_cloud_sync_poll(struct se_app *app);
void se_cloud_sync_close(struct se_app *app);
void se_cloud_sync_now(struct se_app *app, unsigned index);
void se_cloud_sync_pause(struct se_app *app, unsigned index);
int se_cloud_sync_running(const struct se_app *app, const struct se_cloud_account *account);
int se_cloud_sync_paused(const struct se_app *app, const struct se_cloud_account *account);
int se_cloud_sync_line(const struct se_cloud_account *account, unsigned part, const struct ol_status *status, int64_t now, char *text, size_t size);
void se_cloud_tick(struct se_app *app, uint64_t now);
int se_cloud_wait(const struct se_app *app, uint64_t now);
int se_cloud_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_cloud_press(struct se_app *app, int index);
int se_cloud_key(struct se_app *app, const struct se_event *event);
int se_cloud_welcome_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
const struct se_page *se_cloud_header(const struct se_app *app);
const char *se_cloud_service_name(unsigned service);
void se_cloud_dialog_add(struct se_app *app, unsigned service);
void se_cloud_dialog_sign_in(struct se_app *app, unsigned index);
void se_cloud_dialog_details(struct se_app *app, unsigned index);
void se_cloud_dialog_more(struct se_app *app, unsigned index, unsigned uses);
void se_cloud_dialog_answer(struct se_app *app, const struct kl_online_answer *answer);
void se_cloud_dialog_lost(struct se_app *app);
void se_cloud_dialog_end(struct se_app *app);
void se_cloud_dialog_vendor_text(unsigned service, char *text, size_t size);
const char *se_cloud_sync_kind(unsigned part);
const char *se_cloud_use_name(unsigned part);
int se_cloud_sync_ask(struct se_app *app, unsigned part, unsigned op, const char *json, uint32_t *request);
unsigned se_cloud_leave_found(const char *id);
void se_cloud_leave_begin(struct se_app *app, unsigned mode, const char *id, const char *address, unsigned service, unsigned parts, unsigned use);
int se_cloud_leave_reply(struct se_app *app, unsigned part, uint32_t request, const char *json);
int se_cloud_leave_online(struct se_app *app, const struct kl_online_answer *answer);
void se_cloud_leave_lost(struct se_app *app);
void se_cloud_leave_refresh(struct se_app *app);
void se_cloud_leave_end(struct se_app *app);
unsigned se_cloud_leave_copies(const struct se_app *app, const struct se_cloud_account *account);
void se_cloud_files_changed(struct se_app *app);
void se_cloud_files_tick(struct se_app *app, uint64_t now);
int se_cloud_files_wait(const struct se_app *app, uint64_t now);
int se_cloud_files_reply(struct se_app *app, unsigned part, uint32_t request, const char *json);
void se_cloud_files_send(struct se_app *app, unsigned part, const struct se_cloud_file *file, const char *name);
void se_cloud_files_send_all(struct se_app *app);
unsigned se_cloud_files_sent_for(const struct se_app *app, const struct se_cloud_file *file);
struct se_cloud_file *se_cloud_files_find(struct se_app *app, const char *account, const char *key);
void se_cloud_files_free(struct se_app *app);
void se_cloud_files_show(struct se_app *app);
void se_cloud_files_leave(struct se_app *app);
int se_cloud_files_anchor(const struct se_app *app, struct se_cloud_file_target *anchor, int *offset);
void se_cloud_files_restore(struct se_app *app, const struct se_cloud_file_target *anchor, int offset);
int se_cloud_files_back(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_cloud_files_card(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_cloud_files_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_cloud_files_press(struct se_app *app, int index);
int se_cloud_files_key(struct se_app *app, const struct se_event *event);
void se_sharing_press(struct se_app *app, int index);
int se_languages_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_languages_display_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, int base_index);
void se_languages_press(struct se_app *app, int index);
int se_languages_result(struct se_app *app, uint32_t request, int error);
void se_languages_process_event(struct se_app *app, struct kl_process *process, unsigned ready);
void se_languages_close(struct se_app *app);
int se_date_time_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_date_time_press(struct se_app *app, int index);
int se_timezone_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_timezone_press(struct se_app *app, int index);
void se_timezone_copy(struct se_app *app);
void se_timezone_process_event(struct se_app *app, struct kl_process *process, unsigned ready);
void se_timezone_close(struct se_app *app);
void se_sharing_poll(struct se_app *app);
int se_sharing_result(struct se_app *app, uint32_t request, int error);
int se_remote_desktop_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_remote_desktop_press(struct se_app *app, int index);
int se_remote_desktop_key(struct se_app *app, const struct se_event *event);
void se_remote_desktop_poll(struct se_app *app);
int se_remote_desktop_result(struct se_app *app, uint32_t request, int error);
void se_remote_desktop_close(struct se_app *app);
int se_printers_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_printers_press(struct se_app *app, int index);
int se_printers_key(struct se_app *app, const struct se_event *event);
void se_printers_poll(struct se_app *app);

/* The Display page (page-display.c). */
int se_display_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_display_scale_choosable(const struct se_app *app);
int se_display_scale_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_display_press(struct se_app *app, int index);
void se_display_drag(struct se_app *app, int index, int x, unsigned phase);
void se_display_poll(struct se_app *app);
int se_display_wait(const struct se_app *app);
int se_display_result(struct se_app *app, uint32_t request, int error);
int se_printers_result(struct se_app *app, uint32_t request, int error);

/* The Bluetooth page (page-bluetooth.c). */
int se_bluetooth_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_bluetooth_press(struct se_app *app, int index);
void se_bluetooth_poll(struct se_app *app);
int se_bluetooth_wait(const struct se_app *app);
void se_bluetooth_close(struct se_app *app);
int se_bluetooth_result(struct se_app *app, uint32_t request, int error);
void se_storage_stop(struct se_app *app);
void se_storage_empty_trash(struct se_app *app);
void se_storage_poll(struct se_app *app, uint64_t now);
int se_storage_wait(const struct se_app *app);
void se_storage_close(struct se_app *app);
void se_storage_press(struct se_app *app, int index);
int se_storage_cards(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_wired_cancel(struct se_app *app);
int se_wired_check(const struct se_wired *wired, char *message, size_t size);
void se_wired_apply(struct se_app *app);
void se_wired_outcome(struct se_app *app, int error);
int se_wired_type(struct se_wired *wired, const struct se_event *event);
void se_wired_press(struct se_app *app, int index);
int se_wired_key(struct se_app *app, const struct se_event *event);
int se_wired_card(struct se_app *app, struct kl_canvas *canvas, const struct kl_network_link *link, int x, int top, int width);

/* The text fields (widgets.c). */
/*
 * The text fields (widgets.c): libkeiland's kl_field under one
 * kl_ui for every page.  A field's text is wiped when it is closed
 * (se_field_clear).
 */
int se_fields_open(struct kl_text *text);
void se_fields_close(void);
void se_fields_begin(uint64_t now_us);
int se_fields_end(uint64_t now_us);
void se_fields_input(const struct se_event *event);
void se_fields_set_scale(unsigned scale);
struct kl_ui *se_fields_ui(void);
int se_field_key(struct kl_field *field, const struct se_event *event);
unsigned se_field_draw(struct se_app *app, struct kl_canvas *canvas, struct kl_field *field, const struct kl_rect *rect, const char *placeholder, unsigned kind, int focused);

/* What a field holds (se_field_draw): text an input method may write, a secret (dots, no input method), or plain characters (shown, no input method). */
#define SE_FIELD_TEXT		0U
#define SE_FIELD_SECRET		1U
#define SE_FIELD_PLAIN		2U
void se_field_clear(struct kl_field *field);

/* The look and the settings (look.c). */
void se_look_open(struct se_app *app, struct wl_display *display);
void se_look_poll(struct se_app *app, uint64_t now);
int se_look_wait(const struct se_app *app);
void se_look_close(struct se_app *app);
void se_look_set_opacity(struct se_app *app, int percent);
void se_look_set_number(struct se_app *app, const char *key, int value, int fallback);
void se_look_set_wallpaper(struct se_app *app, int index);
int se_look_set(struct se_app *app, const char *key, const char *value);
void se_look_scan(struct se_app *app);
void se_look_choose_picture(struct se_app *app);
void se_look_set_picture(struct se_app *app, const char *path);
void se_look_volumes(struct se_app *app);
void se_look_wallpaper_name(const struct se_app *app, char *name, size_t size);

/* The look's pages (page-look.c). */
int se_appearance_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_wallpaper_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_storage_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_look_press(struct se_app *app, int index);
void se_look_drag(struct se_app *app, int index, int x, unsigned phase);

/* The input and sound pages (page-input.c). */
int se_mouse_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_touchpad_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_keyboard_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_keyboard_layout_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width, int base_index);
int se_sound_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_input_press(struct se_app *app, int index);
void se_input_drag(struct se_app *app, int index, int x, unsigned phase);
int se_power_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_notifications_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_notifications_press(struct se_app *app, int index);
int se_apps_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_apps_press(struct se_app *app, int index);
void se_power_drag(struct se_app *app, int index, int x, unsigned phase);

/* The sound's volume (sound.c), and its page's controls (hit indices). */
#define SE_SOUND_VOLUME		6
#define SE_SOUND_MUTE		7
#define SE_SOUND_OUTPUT_BASE	100
#define SE_SOUND_INPUT_BASE	200
#define SE_SOUND_FORMAT_BASE	300
void se_sound_open(struct se_app *app);
void se_sound_poll(struct se_app *app, uint64_t now);
int se_sound_wait(const struct se_app *app);
void se_sound_close(struct se_app *app);
void se_sound_press(struct se_app *app, int index);
void se_sound_drag(struct se_app *app, int index, int x, unsigned phase);
int se_sound_result(struct se_app *app, uint32_t request, int error);
int se_sound_available(const struct se_app *app);
int se_sound_running(const struct se_app *app);

/* A slider (widgets.c). */
void se_slider_draw(struct se_app *app, struct kl_canvas *canvas, int x, int y, int width, float fraction, int enabled, int index, struct kl_rect *rect);
float se_slider_fraction(const struct kl_rect *rect, int x);
void se_slider_steps(struct se_app *app, int steps);

/* The search (search.c). */
void se_search_set(struct se_app *app, const char *query);
void se_search_end(struct se_app *app);
void se_search_focus(struct se_app *app);
int se_search_open_chosen(struct se_app *app);
void se_search_step(struct se_app *app, int direction);
int se_search_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_search_press(struct se_app *app, int index);

/* The pages' drawing (page-home.c, page-about.c). */
int se_home_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_about_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_about_press(struct se_app *app, int index);
void se_about_follow(struct se_app *app);

/* About's Licenses view (page-licenses.c). */
void se_licenses_open(struct se_app *app);
int se_licenses_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_licenses_press(struct se_app *app, int index);
int se_licenses_key(struct se_app *app, const struct se_event *event);
int se_licenses_back(struct se_app *app);
void se_licenses_leave(struct se_app *app);
void se_licenses_poll(struct se_app *app);
int se_licenses_wait(const struct se_app *app);
void se_licenses_close(struct se_app *app);

/* The Welcome (welcome.c). */
void se_welcome_start(struct se_app *app);
int se_welcome_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_welcome_bar(struct se_app *app, struct kl_canvas *canvas, const struct kl_rect *panel);
int se_welcome_bar_height(void);
int se_welcome_press(struct se_app *app, int index);
int se_welcome_key(struct se_app *app, const struct se_event *event);
void se_welcome_files_failed(struct se_app *app, int error);
void se_welcome_install_failed(struct se_app *app, int error);
int se_welcome_offline(const struct se_app *app);

/* Whether the system runs from its install media with the installer in it (media.c). */
int se_install_offered(const struct kl_machine_install *install);

/* The Users page (page-users.c). */
int se_users_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_users_press(struct se_app *app, int index);
int se_users_key(struct se_app *app, const struct se_event *event);
void se_users_load(struct se_app *app);
int se_users_result(struct se_app *app, uint32_t request, int error);
void se_users_close(struct se_app *app);
int se_users_admin_available(const struct se_app *app);
int se_users_admin_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_users_admin_press(struct se_app *app, int index);
int se_users_admin_key(struct se_app *app, const struct se_event *event);
int se_users_admin_result(struct se_app *app, uint32_t request, int error);
void se_users_admin_wipe(struct se_users *users);
/* A sentence on lines of a width, at size 13, 18 pixels a line: how many it takes, and drawn from a top edge (returns the edge below it). */
int se_text_lines(struct se_app *app, const char *text, int width, int most);
int se_text_lines_draw(struct se_app *app, struct kl_canvas *canvas, const char *text, int x, int y, int width, int most, kl_color color);

/* The Users page's password and sign-in methods (page-users-password.c). */
int se_password_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_password_press(struct se_app *app, int index);
int se_password_result(struct se_app *app, uint32_t request, int error);
void se_password_end(struct se_app *app);

/* The Sign-in page (page-users-keys.c and page-users-pin.c). */
int se_keys_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_keys_press(struct se_app *app, int index);
int se_keys_result(struct se_app *app, uint32_t request, int error);
void se_keys_touched(struct se_app *app);
void se_keys_replugged(struct se_app *app);
void se_keys_changed(struct se_app *app);
void se_keys_close(struct se_app *app);
void se_keys_end(struct se_app *app);
int se_keys_soft_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
int se_keys_soft_press(struct se_app *app, int index);
void se_keys_soft_act(struct se_app *app, unsigned action);
void se_keys_soft_result(struct se_app *app, int error);
const char *se_keys_refusal(struct se_app *app, uint32_t request);
void se_keys_keep_password(struct se_app *app);

/* The popup (dialog.c). */
void se_dialog_open(struct se_app *app, void (*act)(struct se_app *app, unsigned action), int (*ready)(const struct se_app *app));
void se_dialog_close(struct se_app *app);
void se_dialog_dismiss(struct se_app *app);
void se_dialog_step(struct se_app *app, const char *title, unsigned step, unsigned steps, const char *body, const char *primary, int can_back);
void se_dialog_field(struct se_app *app, const char *label, const char *placeholder, unsigned kind, size_t limit);
void se_dialog_digits(struct se_app *app, unsigned index, size_t digits);
void se_dialog_set_text(struct se_app *app, unsigned index, const char *text);
const char *se_dialog_text(const struct se_app *app, unsigned index);
size_t se_dialog_length(const struct se_app *app, unsigned index);
void se_dialog_focus(struct se_app *app, unsigned index);
void se_dialog_text_set(struct se_app *app, const char *body);
void se_dialog_cancel_word(struct se_app *app, const char *word);
void se_dialog_link(struct se_app *app, const char *text);
void se_dialog_error(struct se_app *app, const char *text);
void se_dialog_busy(struct se_app *app, const char *text, int cancellable);
void se_dialog_final(struct se_app *app);
void se_dialog_show(struct se_app *app, const char *text);
void se_dialog_switch(struct se_app *app, const char *label, const char *note, int on);
int se_dialog_switched(const struct se_app *app, unsigned index);
void se_dialog_apart(struct se_app *app, const char *word);
void se_dialog_choice(struct se_app *app, const char *word, const char *note);
void se_dialog_deliberate(struct se_app *app);
void se_dialog_alarm(struct se_app *app, uint64_t at);
void se_dialog_draw(struct se_app *app, struct kl_canvas *canvas);
int se_dialog_press(struct se_app *app, int index);
int se_dialog_key(struct se_app *app, const struct se_event *event);
void se_dialog_tick(struct se_app *app, uint64_t now);
int se_dialog_wait(const struct se_app *app);
void se_users_reload(struct se_app *app);
void se_users_copy(struct se_app *app);
void se_languages_copy(struct se_app *app);
void se_languages_reloaded(struct se_app *app, int error);

/* The readings of the computer asked of the desktop (machine.c). */
void se_machine_open(struct se_app *app);
void se_machine_want(struct se_app *app, unsigned parts);
uint32_t se_machine_ask_now(struct se_app *app, unsigned parts);
int se_machine_reading(const struct se_app *app, unsigned part);
int se_machine_known(const struct se_app *app, unsigned part);
int se_machine_offered(const struct se_app *app);
void se_machine_follow(struct se_app *app);
int se_machine_result(struct se_app *app, uint32_t request, int error);
void se_machine_poll(struct se_app *app, uint64_t now);
int se_machine_wait(const struct se_app *app);

/* The Updates page (page-updates.c). */
int se_updates_draw(struct se_app *app, struct kl_canvas *canvas, int x, int top, int width);
void se_updates_press(struct se_app *app, int index);
void se_updates_copy(struct se_app *app);
void se_updates_process_event(struct se_app *app, struct kl_process *process, unsigned ready);
void se_updates_close(struct se_app *app);

#endif

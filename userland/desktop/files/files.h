/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of files, the file manager of the zedBSD desktop.
 *
 * The interface (ui*.c) draws the window's frame on a CPU canvas and reads
 * the window's input as fm_event values; it knows nothing of Wayland or
 * Vulkan.  window.c turns the Wayland window's input into those events,
 * present.c shows each drawn frame through Vulkan, menu.c gives the compositor
 * the menus through libkeiland, and main.c ties them together.  The model
 * (dir.c, nav.c, mime.c, places.c and the files after them) keeps what the
 * interface shows: the listed places, the history, the selection, the file
 * operations.
 */

#ifndef FILES_H
#define FILES_H

#include <keiland/keiland.h>
#include "ops.h"

#include "userland/desktop/open-with/open-with.h"
#include "userland/desktop/panes/panes.h"
#include "userland/desktop/paths.h"

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

/* The pool of threads and its jobs (work.h). */
struct fm_work;
struct fm_work_pool;

/* The longest path and name the file manager handles, with the terminating NUL. */
#define FM_PATH_MAX		1024
#define FM_NAME_MAX		256

/* How many tabs a window has, how far back a tab's history goes. */
#define FM_TABS			8
#define FM_HISTORY		64

/* The most parts the path in the toolbar has. */
#define FM_CRUMBS		32

/* How many clickable regions one frame records. */
#define FM_HITS			1024

/* How many places the sidebar lists. */
#define FM_PLACES		72

/* How long a folder may take to be listed before the window says it is loading, and that it still waits, in milliseconds. */
#define FM_LOADING_MS		300U
#define FM_WAITING_MS		10000U

/* An item count not known yet, and one that cannot be known (neither is shown). */
#define FM_COUNT_UNKNOWN	(-1)
#define FM_COUNT_NONE		(-2)

/* The most folders counted by one job. */
#define FM_COUNTS		64U

/* The list view's header and row heights (ui-list.c; the keyboard and the rubber band use them too). */
#define FM_LIST_HEADER		30
#define FM_LIST_ROW		28

/* The desktop's wallpaper, which the dashboard's hero card shows (a PNG). */
#define FM_WALLPAPER		KEILAND_DATADIR "/keiland/wallpaper.png"

/* The window's size when the compositor leaves it to the program. */
#define FM_WIDTH		1120
#define FM_HEIGHT		720

/*
 * The colors of the interface (quiet, color only for the
 * selection): libkeiland's theme of the appearance the compositor told last,
 * with a few of Files' own (palette.c).  Every colour is read through
 * fm_palette.
 */
struct fm_palette {
	/* The window's ground, at the top and at the bottom (a gradient). */
	kl_color background_top;
	kl_color background_bottom;

	/* A panel, its edge and its rim on glass, and the sidebar on the plain ground. */
	kl_color panel;
	kl_color panel_edge;
	kl_color panel_rim;
	kl_color sidebar;

	/* The tints a glass window lays over the compositor's frosted glass: the sidebar's veil, and the content's and the preview's a little stronger one (the glass shows through; the items stay easy to read). */
	kl_color glass_sidebar;
	kl_color glass_content;

	/* A card's shadow. */
	kl_color shadow;

	/* The text: the main ink, the secondary, the faint, a heading's, and an icon's. */
	kl_color text;
	kl_color text_secondary;
	kl_color text_faint;
	kl_color title;
	kl_color icon;

	/* The accent, a selection with and without the keyboard, the pointer's hover, a folder and a separator. */
	kl_color accent;
	kl_color selection;
	kl_color selection_inactive;
	kl_color hover;
	kl_color folder;
	kl_color separator;

	/* A button's ground and under the pointer, a card's inner ground, a tile behind an icon, and a progress bar's rail. */
	kl_color button;
	kl_color button_lit;
	kl_color inner;
	kl_color tile;
	kl_color rail;

	/* The ink of text and marks on the accent, and the accent as the colour of text. */
	kl_color accent_ink;
	kl_color accent_text;
};

/* The set in use, made the theme's of now, or that with an accent's colours (palette.c). */
extern const struct fm_palette *fm_palette;
void fm_palette_set(void);
void fm_palette_take(const struct kl_accent *values);

#define FM_COLOR_BACKGROUND_TOP	(fm_palette->background_top)
#define FM_COLOR_BACKGROUND_BOTTOM	(fm_palette->background_bottom)
#define FM_COLOR_PANEL		(fm_palette->panel)
#define FM_COLOR_PANEL_EDGE	(fm_palette->panel_edge)
#define FM_COLOR_PANEL_RIM	(fm_palette->panel_rim)
#define FM_COLOR_SIDEBAR		(fm_palette->sidebar)
#define FM_COLOR_GLASS_SIDEBAR	(fm_palette->glass_sidebar)
#define FM_COLOR_GLASS_CONTENT	(fm_palette->glass_content)
#define FM_COLOR_SHADOW		(fm_palette->shadow)
#define FM_COLOR_TEXT		(fm_palette->text)
#define FM_COLOR_TEXT_SECONDARY	(fm_palette->text_secondary)
#define FM_COLOR_TEXT_FAINT	(fm_palette->text_faint)
#define FM_COLOR_TITLE		(fm_palette->title)
#define FM_COLOR_ICON		(fm_palette->icon)
#define FM_COLOR_ACCENT		(fm_palette->accent)
#define FM_COLOR_ACCENT_INK	(fm_palette->accent_ink)
#define FM_COLOR_ACCENT_TEXT	(fm_palette->accent_text)
#define FM_COLOR_SELECTION	(fm_palette->selection)
#define FM_COLOR_SELECTION_INACTIVE	(fm_palette->selection_inactive)
#define FM_COLOR_HOVER		(fm_palette->hover)
#define FM_COLOR_FOLDER		(fm_palette->folder)
#define FM_COLOR_SEPARATOR	(fm_palette->separator)
#define FM_COLOR_BUTTON		(fm_palette->button)
#define FM_COLOR_BUTTON_LIT	(fm_palette->button_lit)
#define FM_COLOR_INNER		(fm_palette->inner)
#define FM_COLOR_TILE		(fm_palette->tile)
#define FM_COLOR_RAIL		(fm_palette->rail)

/* The modifier keys held with an input, the file manager's own bits. */
#define FM_MOD_SHIFT		0x01U
#define FM_MOD_CTRL		0x02U
#define FM_MOD_ALT		0x04U
#define FM_MOD_SUPER		0x08U

/* The pointer buttons, as evdev codes (BTN_LEFT, BTN_RIGHT, BTN_MIDDLE). */
#define FM_BUTTON_LEFT		0x110U
#define FM_BUTTON_RIGHT		0x111U
#define FM_BUTTON_MIDDLE	0x112U

/*
 * The kinds of input the window gives the interface.  The drop events are
 * a drag and drop from the compositor: one comes over the window
 * (pressed: it is this window's own drag; focused: it carries file names),
 * moves, leaves, or is dropped; the part of the titlebar's path it is over
 * (action: the control, button: the part; action 0 for none); the action
 * the compositor chose (action); and the end of this window's own drag that left
 * it (pressed: dropped somewhere).
 */
enum fm_event_type {
	FM_EVENT_MOTION,
	FM_EVENT_BUTTON,
	FM_EVENT_AXIS,
	FM_EVENT_LEAVE,
	FM_EVENT_KEY,
	FM_EVENT_FOCUS,
	FM_EVENT_ACTION,
	FM_EVENT_DROP_ENTER,
	FM_EVENT_DROP_MOTION,
	FM_EVENT_DROP_LEAVE,
	FM_EVENT_DROP,
	FM_EVENT_DROP_PART,
	FM_EVENT_DROP_ACTION,
	FM_EVENT_DRAG_DONE,
	FM_EVENT_TEXT,
	FM_EVENT_TEXT_DELETE,
	FM_EVENT_PREEDIT
};

/* The longest text an input method sends at once, with its NUL (KL_WINDOW_TEXT_MAX). */
#define FM_TEXT_INPUT_MAX	256U

/* The drag and drop actions the compositor chooses between (wl_data_device_manager's dnd_action). */
#define FM_DND_COPY		1U
#define FM_DND_MOVE		2U
#define FM_DND_ASK		4U

/*
 * One input: where the pointer is, which button or key, and the modifiers
 * held.  serial is the compositor's serial of a button press (a context
 * menu answers it).
 */
struct fm_event {
	unsigned type;
	int x;
	int y;
	uint32_t button;
	int pressed;
	int scroll;
	uint32_t key;
	uint32_t modifiers;
	uint32_t serial;
	uint64_t time;
	int focused;
	uint32_t action;
	char text[FM_TEXT_INPUT_MAX];
	uint32_t before;

	/* A composed text's cursor, and the code that names its whole text (kl_window_preedit_text). */
	int32_t begin;
	int32_t end;
	uint32_t code;
};

/*
 * What an entry is, which decides its icon and how it opens.
 */
enum fm_category {
	FM_CATEGORY_FOLDER,
	FM_CATEGORY_FILE,
	FM_CATEGORY_TEXT,
	FM_CATEGORY_CODE,
	FM_CATEGORY_IMAGE,
	FM_CATEGORY_AUDIO,
	FM_CATEGORY_VIDEO,
	FM_CATEGORY_ARCHIVE,
	FM_CATEGORY_PDF,
	FM_CATEGORY_EXECUTABLE,
	FM_CATEGORY_DOCUMENT,
	FM_CATEGORY_FONT,
	FM_CATEGORY_MODEL,
	FM_CATEGORY_LINK
};

/*
 * A file's type: its MIME name, what the interface calls it, and its
 * category.  The table of them lives in mime.c for the whole run.
 */
struct fm_mime {
	const char *type;
	const char *kind;
	unsigned category;
};

/*
 * One item of a listed place: a file or a folder with what was learned
 * of it when it was listed.
 *
 * The name and the path are allocated with the listing and freed with it.
 * detail is a second line some places show (a search result's folder, a
 * trashed file's original place); NULL otherwise.
 */
struct fm_entry {
	char *name;
	char *path;
	char *detail;
	const struct fm_mime *mime;
	uint64_t size;
	uint64_t blocks;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	time_t modified;
	time_t changed;
	time_t accessed;
	time_t extra_time;
	int folder;
	int link;
	int child_count;
	int selected;
	int cut;

	/* Whether the figures were asked for (fm_dir_status), and the item's place in the reading they come from. */
	int known;
	size_t place;
};

/*
 * The items of one place, as last read.
 *
 * error is the errno value of a place that could not be read (0 when it
 * was); modified is the folder's own modification time when it was read,
 * which tells whether it changed since.
 */
struct fm_listing {
	struct fm_entry *entries;
	size_t count;
	size_t capacity;
	int error;
	time_t modified;
};

/*
 * The kinds of place a tab can show.
 */
enum fm_location_kind {
	FM_LOCATION_TODAY,
	FM_LOCATION_FOLDER,
	FM_LOCATION_RECENTS,
	FM_LOCATION_TRASH,
	FM_LOCATION_SEARCH
};

/*
 * A place a tab shows: its kind and its path (a folder) or query.
 */
struct fm_location {
	unsigned kind;
	char path[FM_PATH_MAX];
};

/*
 * One step of a tab's history, with how the place was left: its scroll
 * and the item that had the keyboard's cursor.
 */
struct fm_visit {
	struct fm_location location;
	int scroll;
	char cursor[FM_NAME_MAX];
};

/*
 * One item's place on the desktop: its cell, the column
 * counted from the right edge (0 the rightmost) and the row from the top;
 * column -1 when the desktop has no cell left for it.
 */
struct fm_desktop_place {
	int column;
	int row;
};

/*
 * A place the user gave an item (by moving it), kept in the desktop's
 * layout file by the item's name.
 */
struct fm_desktop_saved {
	char name[FM_NAME_MAX];
	int column;
	int row;
};

/*
 * What a desktop cell was last drawn with: its place, whether
 * it was selected or faded (cut), and its thumbnail (NULL for none).  A
 * frame redraws only the cells whose record changed, when nothing else
 * did.
 */
struct fm_desktop_painted {
	const struct kl_image *thumb;
	int column;
	int row;
	int selected;
	int cut;
	uint8_t cloud_mark;
};

/*
 * The desktop's state (files --desktop): each item's
 * place (places, one an entry of the tab's listing, remade when the
 * listing or the size changes), the saved places read from the layout file
 * (loaded says they were read), the places the items were shown at by name
 * (shown, so that a new item takes a free cell without moving the others;
 * only in memory), the size laid out
 * for, the listing laid out (its count, time and a hash of its names in
 * order, which a rename changes), the rubber band being
 * dragged (band, from its start to the pointer; painted_band says the kept
 * frame has the band drawn at painted_band_rect, which the next frame
 * draws again only where it changed), the last left click (for
 * a double click: its item and time), and the number of items the last
 * logged layout had plus one (0 before the first).
 *
 * The drag of items: a left press held on an item (pressing,
 * the item and where; press_alone when a plain click on a selected item
 * selects it alone at the release instead of at the press), which becomes the compositor's drag and drop once it
 * moves (dragging, until the drag's end); a drop over the desktop has its
 * target in drop_item (a folder item, or -1 for the desktop itself) and
 * drop_column and drop_row (the cell under it, -1 for none); drop_place
 * says a drop of the desktop's own items on the desktop moves them to
 * cells (no file moves), carried out with the drop.
 *
 * The frame kept in the canvas: painted says the canvas holds
 * a whole frame of the listing (its count, time and names' hash) at
 * painted_width by painted_height with nothing over the items (no band,
 * drop target, message, question or field), and painted_cells what each
 * item's cell was drawn with; fm_desktop_repaint forgets it.
 */
struct fm_desktop {
	struct fm_desktop_place *places;
	size_t place_count;
	struct fm_desktop_saved *saved;
	size_t saved_count;
	struct fm_desktop_saved *shown;
	size_t shown_count;
	int loaded;
	int width;
	int height;
	size_t laid_count;
	time_t laid_modified;
	uint32_t laid_names;
	/* A recovered directory read must refresh pruning even when its names did not change. */
	int laid_error;
	int band;
	int band_x;
	int band_y;
	int pointer_x;
	int pointer_y;
	int click_index;

	/* The second press opens only on release; movement spends it as a drag. */
	int press_open;
	uint64_t click_ms;
	int logged;
	/* Selection press time for the next successful frame log; zero means no sample pending. */
	uint64_t select_ms;
	int pressing;
	int press_alone;
	int press_index;
	int press_x;
	int press_y;
	int dragging;
	int drop_item;
	int drop_column;
	int drop_row;
	int drop_place;
	int painted;
	int painted_band;
	struct kl_rect painted_band_rect;
	int painted_width;
	int painted_height;
	size_t painted_count;
	time_t painted_modified;
	uint32_t painted_names;
	struct fm_desktop_painted *painted_cells;

	/*
	 * The folder shown, followed from the user's directories' file
	 * (desktop-folder.c): the folder and the online account it belongs to
	 * (empty for a folder of this computer); while that account's folder
	 * cannot be shown yet, since when and what is drawn for it (0 nothing,
	 * 1 the words, 2 the card), the service's name for the words (empty for
	 * a folder outside Cloud), and where the card's button was drawn (no
	 * width while there is no card).
	 */
	char folder[FM_PATH_MAX];
	char account[64];
	int waiting;
	uint64_t waiting_since;
	int waiting_stage;
	char service[FM_NAME_MAX];
	struct kl_rect local_button;
	/* The words' chip as last drawn (no width without it), when its mark last turned, and whether the button is lit. */
	struct kl_rect chip;
	uint64_t spun_at;
	int button_lit;
};

/*
 * One tab: its history (like a browser's), the place it shows now and
 * where in it the user is.
 */
struct fm_tab {
	struct fm_visit history[FM_HISTORY];
	int history_count;
	int history_index;
	struct fm_listing listing;
	int scroll;
	int cursor;
	int anchor;
	uint64_t checked_at;
	/* The item from which the next check looks for files written since. */
	size_t check_next;

	/*
	 * The reading of the place shown and the check of it, away from the
	 * window's thread (NULL for none); whether to read once more after the
	 * reading, whether the place was slow to answer, whether its items were
	 * listed since the tab came here, whether the item with the cursor opens
	 * once they are, and when the reading began (0 until a tick tells).
	 */
	struct fm_work *reading;
	struct fm_work *check;
	int reading_again;
	int slow;
	int listed;
	int open_listed;
	uint64_t reading_since;

	/* Whether the names are shown while the reading still asks for the figures. */
	int named;

	/* The job counting the items of its folders (counts.c); NULL when none runs. */
	struct fm_work *counting;
};

/*
 * The sections of the sidebar.  The value finds the title in ui_draw_sidebar;
 * the order on the screen is the order fm_places_init adds the places in.
 */
enum fm_place_section {
	FM_SECTION_FAVORITES,
	FM_SECTION_LOCATIONS,
	FM_SECTION_DEVICES,
	FM_SECTION_CLOUD,
	FM_SECTION_SERVERS
};

/* The most removable devices shown, and how long and how often a new one blinks. */
#define FM_DEVICES_MAX		16
#define FM_DEVICE_BLINK_MS	1800U
#define FM_DEVICE_BLINK_PERIOD	600U

/*
 * One removable device (a USB stick's volume) as the desktop
 * tells it: its ID, the name shown (its label), where it is mounted ("" when
 * it is not), whether it is new (inserted and never mounted since), and
 * when its blinks began (0: not blinking).
 */
struct fm_device {
	char id[64];
	char name[64];
	char path[FM_PATH_MAX];
	int mounted;
	int fresh;
	uint64_t blink_at;
	/* Its file system ("fat", "ufs"; "" when not told) and size in bytes (0 when not told), for the mount's question. */
	char fs[8];
	uint64_t bytes;
};

/* How many cloud places a user may have at once. */
#define FM_CLOUD_PLACES		16

/*
 * What badge an item carries for cloud synchronization: none (on this
 * computer and synced), not on this computer yet, syncing, or failed.
 */
enum fm_cloud_state {
	FM_CLOUD_NONE,
	FM_CLOUD_AWAY,
	FM_CLOUD_MOVING,
	FM_CLOUD_FAILED
};

/*
 * One mounted cloud storage folder reported by the sync daemon, the account
 * it belongs to, and how that account is: its mark (enum fm_cloud_state) and
 * whether it is offline or turned off.
 */
struct fm_cloud_place {
	char account[33];
	char service[32];
	char path[FM_PATH_MAX];
	unsigned mark;
	int quiet;
};

/* How many servers the sidebar shows, as many as may be registered. */
#define FM_SERVER_PLACES	32

/* What the user asks of a server's row. */
enum fm_server_act {
	FM_SERVER_OPEN,			/* its folder, after connecting when it is not mounted */
	FM_SERVER_CONNECT,
	FM_SERVER_DISCONNECT,
	FM_SERVER_SETTINGS		/* the window of Remote Files */
};

/*
 * One server of Remote Files as its daemon tells it: its registration, its
 * name, where it is or is to be mounted, how its connection is, and what its
 * row shows (enum fm_cloud_state, and whether it is quiet).
 */
struct fm_server_place {
	char account[33];
	char name[256];
	char path[FM_PATH_MAX];
	char phase[12];
	int mounted;
	int writable;
	unsigned mark;
	int quiet;
};

/*
 * One place in the sidebar: its section, icon, label and where it leads;
 * missing marks a favorite whose folder is not there (or a server not
 * mounted), fixed one of the two places that head the Favorites (Today and
 * Home), cloud a mounted cloud storage folder and server a server of Remote
 * Files (index + 1 in places.servers), each with its mark and whether it is
 * quiet; desktop marks the Favorites' Desktop, whose path is the user's
 * desktop folder of now.
 */
struct fm_place {
	unsigned section;
	unsigned icon;
	char label[64];
	struct fm_location location;
	int missing;
	int fixed;
	int device;
	int cloud;
	unsigned mark;
	int quiet;
	int server;
	int desktop;
};

/*
 * One part of the path in the toolbar: its label and the place it leads to.
 */
struct fm_crumb {
	char label[FM_NAME_MAX];
	struct fm_location location;
};

/*
 * The sidebar's places, in their order.
 */
struct fm_places {
	struct fm_place items[FM_PLACES];
	int count;

	/* The removable devices, which fm_places_init keeps and shows in the Devices section (device is index + 1). */
	struct fm_device devices[FM_DEVICES_MAX];
	int device_count;

	/* The cloud storage mounts, which fm_places_init keeps and shows in the Cloud section. */
	struct fm_cloud_place clouds[FM_CLOUD_PLACES];
	int cloud_count;

	/* The servers of Remote Files, which fm_places_init keeps and shows in the Servers section. */
	struct fm_server_place servers[FM_SERVER_PLACES];
	int server_count;

	/* The line of the list of favorites that means the Desktop (<home>/Desktop), whatever folder it leads to. */
	char desktop_line[FM_PATH_MAX];
};

/*
 * How the items of a folder are shown.
 */
enum fm_view {
	FM_VIEW_ICONS,
	FM_VIEW_LIST
};

/*
 * What the items are sorted by (FM_SORT_COUNT is none).
 */
enum fm_sort {
	FM_SORT_NAME,
	FM_SORT_KIND,
	FM_SORT_SIZE,
	FM_SORT_MODIFIED,
	FM_SORT_COUNT
};

/*
 * The columns of the list view; the app's columns are a mask of their
 * bits.  Location and Date Deleted are added by the places that need them.
 */
enum fm_column {
	FM_COLUMN_NAME,
	FM_COLUMN_KIND,
	FM_COLUMN_SIZE,
	FM_COLUMN_MODIFIED,
	FM_COLUMN_CHANGED,
	FM_COLUMN_OWNER,
	FM_COLUMN_LOCATION,
	FM_COLUMN_DELETED,
	FM_COLUMN_COUNT
};

/* The columns shown unless the user chooses others. */
#define FM_COLUMNS_DEFAULT	((1U << FM_COLUMN_KIND) | (1U << FM_COLUMN_SIZE) | (1U << FM_COLUMN_MODIFIED))

/*
 * Where the keyboard's input goes inside the window.
 */
enum fm_focus {
	FM_FOCUS_CONTENT,
	FM_FOCUS_LOCATION,
	FM_FOCUS_SEARCH,
	FM_FOCUS_RENAME
};

/*
 * What a key did to a text field.
 */
enum fm_field_result {
	FM_FIELD_NONE,
	FM_FIELD_MOVED,
	FM_FIELD_CHANGED,
	FM_FIELD_ENTER,
	FM_FIELD_CANCEL
};

/*
 * A one-line text field: UTF-8 text, the cursor and the other end of the
 * selection (byte offsets on character boundaries).
 */
struct fm_field {
	char text[FM_PATH_MAX];
	size_t length;
	size_t cursor;
	size_t anchor;
};

/*
 * The kinds of clickable region a frame records, which the pointer's
 * input is matched against.
 */
enum fm_hit_kind {
	FM_HIT_NONE,
	FM_HIT_PLACE,
	FM_HIT_ITEM,
	FM_HIT_CONTENT,
	FM_HIT_HEADER,
	FM_HIT_CARD,
	FM_HIT_RECENT,
	FM_HIT_SHOW_ALL,
	FM_HIT_TAB,
	FM_HIT_TAB_CLOSE,
	FM_HIT_SCOPE,
	FM_HIT_OVERLAY,
	FM_HIT_BUTTON,
	FM_HIT_SECTION,
	FM_HIT_COLUMN_EDGE
};

/*
 * One clickable region of the last frame: where it is, what it is and
 * which one (an item's index, a place's, a crumb's).
 */
struct fm_hit {
	struct kl_rect rect;
	unsigned kind;
	int index;
};

/* How many separate parts of the window a frame drawn by parts draws at most (fm_ui_damage). */
#define FM_DAMAGE_PARTS		2

/* How many glass panels a frame has at most: the sidebar, the content (with its tabs) and the preview. */
#define FM_PANELS		3

/* The kind of glass panel the window has: a card floating in the window. */
#define FM_PANEL_CARD		0U

/*
 * One part of the window that stands on the compositor's frosted glass: its
 * rectangle in the window, its corners' radius and its kind.  The frame's
 * panels are worked out from its layout (fm_ui_panels) and handed to
 * the compositor with the frame.
 */
struct fm_panel {
	struct kl_rect rect;
	int radius;
	unsigned kind;
};

/*
 * The panels of the last frame, where the drawing put them.  The content's
 * card holds the row of tabs (when there are two or more) over the
 * content, whose items are drawn under the row.
 */
struct fm_layout {
	struct kl_rect tabbar;
	struct kl_rect sidebar;
	struct kl_rect card;
	struct kl_rect content;
	struct kl_rect preview;
	struct kl_rect items;
	int grid_left;
	int columns;
	int cell_width;
	int cell_height;
	int content_height;
	int sidebar_height;
};

/* A search's longest query, how many words of a kind it keeps and how long a word is, and its most results. */
#define FM_SEARCH_QUERY		256
#define FM_SEARCH_WORDS		8
#define FM_SEARCH_WORD		64
#define FM_SEARCH_RESULTS	5000U

/*
 * A folder a search is walking: its open directory and its path.
 */
struct search_walk {
	void *directory;
	char path[FM_PATH_MAX];
};

/*
 * A search in progress: what it wants (names, extensions, kinds),
 * where it looks, and the folders it is walking.
 */
struct fm_search {
	int active;
	char names[FM_SEARCH_WORDS][FM_SEARCH_WORD];
	int name_count;
	char extensions[FM_SEARCH_WORDS][FM_SEARCH_WORD];
	int extension_count;
	unsigned categories;
	char base[FM_PATH_MAX];
	int hidden;
	unsigned long visited;
	struct search_walk *walks;
	size_t walk_count;
	size_t walk_capacity;
};

/*
 * Where a search looks: the folder it was started in, the home folder, or
 * the whole computer.
 */
enum fm_scope {
	FM_SCOPE_FOLDER,
	FM_SCOPE_HOME,
	FM_SCOPE_COMPUTER
};

/* How many recent files and folders the dashboard shows. */
#define FM_HOME_RECENTS		6
#define FM_HOME_FOLDERS		6
#define FM_HOME_CARDS		6

/*
 * A folder card of the dashboard: the folder, its name and how many items
 * it holds.
 */
struct fm_home_card {
	char path[FM_PATH_MAX];
	char label[64];
	int count;
	time_t modified;	/* the folder's, when its items were counted */
	time_t counted;		/* when they were */
};

/*
 * A recent file of the dashboard: its path and when it was opened.
 */
struct fm_home_recent {
	char path[FM_PATH_MAX];
	time_t time;
};

/*
 * What the home dashboard shows, gathered when it is shown: the folder
 * cards, the recent files and folders, and the hero card's words.
 */
struct fm_dashboard {
	struct fm_home_card cards[FM_HOME_CARDS];
	int card_count;
	struct fm_home_recent recents[FM_HOME_RECENTS];
	int recent_count;
	char folders[FM_HOME_FOLDERS][FM_PATH_MAX];
	int folder_count;
	char greeting[128];
	char summary[160];
	int opened_today;
	long hours;	/* the part of the day it was gathered in (fm_home_hours) */
};

/* How many thumbnails are kept, and the longest side of one. */
#define FM_THUMBS		64
#define FM_THUMB_SIDE		256

/* How many thumbnails are made at once, each by a child of its own. */
#define FM_THUMB_MAKERS		2

/*
 * The pictures made without waiting besides the thumbnails:
 * Quick Look's and the preview pane's, and the Today page's hero.
 */
#define FM_PICTURE_PEEK		0U
#define FM_PICTURE_HERO		1U
#define FM_PICTURES		2U

/* How many records the cache on disk holds before it is trimmed, and how many the trim leaves. */
#define FM_THUMB_RECORDS_MAX	2000U
#define FM_THUMB_RECORDS_KEEP	1800U

/*
 * One kept thumbnail: the file it was made from as the file was then (its
 * path and modification time), the small picture, and when it was last
 * drawn.
 *
 * failed marks a file that could not be read as a picture, so that it is
 * not read again every frame; a file changed since is another file;
 * pending marks the one a child is making.  An empty path is
 * a free slot.  A failure is kept in the cache on disk too,
 * so the file is not tried again in the next session either.
 */
struct fm_thumb {
	char path[FM_PATH_MAX];
	time_t modified;
	struct kl_image image;
	uint64_t used;
	int failed;
	int pending;
};

/*
 * A thumbnail's file as it was when it was looked at (thumb-cache.c): the
 * record's place in the cache, the stamp the record must say, and the
 * file's time and size.
 */
struct fm_thumb_file {
	char record[FM_PATH_MAX];
	char stamp[160];
	time_t modified;
	uint64_t size;
};

/* How much of a file is read to preview it, and how many of its lines are kept. */
#define FM_PEEK_BYTES		16384U
#define FM_PEEK_LINES		60

/*
 * What was read of one file to show it in the preview and Quick Look: its
 * type as its contents tell it, its first lines when it is text, and its
 * picture when Quick Look shows it large.
 *
 * It is kept for one file (its path and modification time) and read again
 * when another is shown.  text holds up to FM_PEEK_LINES lines and is
 * allocated with it; NULL when the file is not text.
 */
struct fm_peek {
	char path[FM_PATH_MAX];
	time_t modified;
	const struct fm_mime *mime;
	char *text;
	size_t text_length;
	int line_count;
	struct kl_image picture;
	int picture_tried;
	int picture_pending;
};

/* How many ways a file is offered (open-with.h: a way's name and command). */
#define FM_OPENERS		OW_WAYS

/* The most archives waiting to be extracted. */
#define FM_EXTRACT_QUEUE	32

/* How many extended attributes the information lists, and the longest name it keeps of one. */
#define FM_INFO_ATTRIBUTES	12
#define FM_INFO_ATTRIBUTE_NAME	96

/*
 * One extended attribute of a file: its name (the information shows the
 * names only).
 */
struct fm_attribute {
	char name[FM_INFO_ATTRIBUTE_NAME];
};

/*
 * Where the checksum of the information's file is: not asked for, being
 * computed, done, or failed.
 */
enum fm_checksum_state {
	FM_CHECKSUM_NONE,
	FM_CHECKSUM_RUNNING,
	FM_CHECKSUM_DONE,
	FM_CHECKSUM_FAILED
};

/* How far the adding up of what a folder holds went. */
enum {
	FM_SIZE_NONE,
	FM_SIZE_RUNNING,
	FM_SIZE_DONE,
	FM_SIZE_FAILED
};

/*
 * What the information card (Get Info) shows of one file or folder,
 * gathered when the card opens: its status as lstat sees it (and the
 * target of a link), its type, extended attributes, and the ways it
 * can be opened; its SHA-256 checksum is computed only when asked for, a
 * piece each round of the main loop.
 *
 * checksum_descriptor is the open file while the checksum runs (-1
 * otherwise), and checksum_context its hash state, allocated with it; both
 * go when the checksum ends or the card closes (fm_info_release).
 *
 * several is how many items the card speaks of when more than one is
 * selected (0 for one item): path is then the first one's, folders how
 * many of them are folders, size the files' total, and mime their kind
 * when they share one (NULL otherwise).
 *
 * What the folders hold is added up a piece at a time (size_state):
 * size_total and size_files grow while it runs, size_context is the walk,
 * size_unread is set when a folder could not be read, size_cloud when a
 * folder in cloud storage was left out, and size_shown_at is when the
 * running total was last drawn.
 */
struct fm_info {
	char path[FM_PATH_MAX];
	int several;
	int folders;
	int error;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	uint64_t size;
	long links;
	time_t modified;
	time_t changed;
	time_t accessed;
	int folder;
	int child_count;
	char target[FM_PATH_MAX];
	const struct fm_mime *mime;
	struct fm_attribute attributes[FM_INFO_ATTRIBUTES];
	int attribute_count;
	int attributes_more;
	struct ow_way openers[FM_OPENERS];
	int opener_count;
	unsigned checksum_state;
	char checksum[72];
	int checksum_error;
	int checksum_descriptor;
	void *checksum_context;
	uint64_t checksum_done;
	unsigned size_state;
	uint64_t size_total;
	uint64_t size_files;
	int size_unread;
	int size_cloud;
	uint64_t size_shown_at;
	void *size_context;
};

/*
 * What the menus ask the window to do (ui-menu.c).  Each menu item
 * reports one; the ranges at the end carry an index (a list column, a way
 * to open the selection, an app to always open with, a place to move to).
 */
enum fm_action {
	FM_ACTION_NONE,
	FM_ACTION_NEW_WINDOW,
	FM_ACTION_NEW_FOLDER,
	FM_ACTION_OPEN,
	FM_ACTION_GET_INFO,
	FM_ACTION_TRASH,
	FM_ACTION_CLOSE_WINDOW,
	FM_ACTION_UNDO,
	FM_ACTION_REDO,
	FM_ACTION_CUT,
	FM_ACTION_COPY,
	FM_ACTION_PASTE,
	FM_ACTION_DUPLICATE,
	FM_ACTION_SELECT_ALL,
	FM_ACTION_RENAME,
	FM_ACTION_VIEW_ICONS,
	FM_ACTION_VIEW_LIST,
	FM_ACTION_SORT_NAME,
	FM_ACTION_SORT_KIND,
	FM_ACTION_SORT_SIZE,
	FM_ACTION_SORT_MODIFIED,
	FM_ACTION_SHOW_SIDEBAR,
	FM_ACTION_SHOW_PREVIEW,
	FM_ACTION_SHOW_HIDDEN,
	FM_ACTION_BACK,
	FM_ACTION_FORWARD,
	FM_ACTION_ENCLOSING,
	FM_ACTION_GO_HOME,
	FM_ACTION_GO_DESKTOP,
	FM_ACTION_GO_DOCUMENTS,
	FM_ACTION_GO_DOWNLOADS,
	FM_ACTION_GO_RECENTS,
	FM_ACTION_GO_COMPUTER,
	FM_ACTION_GO_TRASH,
	FM_ACTION_GO_LOCATION,
	FM_ACTION_FIND,
	FM_ACTION_MINIMIZE,
	FM_ACTION_ZOOM,
	FM_ACTION_HELP,
	FM_ACTION_SHORTCUTS,
	FM_ACTION_ABOUT,
	FM_ACTION_NEW_TAB,
	FM_ACTION_CLOSE_TAB,
	FM_ACTION_NEXT_TAB,
	FM_ACTION_PREVIOUS_TAB,
	FM_ACTION_OPEN_IN_NEW_TAB,
	FM_ACTION_PUT_BACK,
	FM_ACTION_DELETE_NOW,
	FM_ACTION_EMPTY_TRASH,
	FM_ACTION_PLACE_NEW_TAB,
	FM_ACTION_PLACE_REMOVE,
	FM_ACTION_DROP_MOVE,
	FM_ACTION_DROP_COPY,
	FM_ACTION_DROP_LINK,
	FM_ACTION_DROP_CANCEL,
	FM_ACTION_SHOW_IN_FILES,
	FM_ACTION_CLEAN_UP,
	FM_ACTION_CHANGE_WALLPAPER,
	FM_ACTION_OPEN_IN_NEW_WINDOW,
	FM_ACTION_CLOUD_DOWNLOAD,
	FM_ACTION_CLOUD_FREE,
	FM_ACTION_CLOUD_DETAILS,
	FM_ACTION_SERVER_CONNECT,
	FM_ACTION_SERVER_DISCONNECT,
	FM_ACTION_SERVER_SETTINGS,
	FM_ACTION_SET_WALLPAPER,
	FM_ACTION_EXTRACT,
	FM_ACTION_COLUMN_FIRST = 100,
	FM_ACTION_OPEN_WITH_FIRST = 200,
	FM_ACTION_ALWAYS_WITH_FIRST = 400,
	FM_ACTION_USE_SYSTEM_DEFAULT = 450,
	/* The context menu's Move To: the selection moved to the sidebar's place of this index. */
	FM_ACTION_MOVE_TO_FIRST = 500
};

/*
 * What the window asks of its Wayland side after an action (main.c):
 * nothing, a new window, minimizing, zooming (maximizing or back), or
 * closing.
 */
enum fm_request {
	FM_REQUEST_NONE,
	FM_REQUEST_NEW_WINDOW,
	FM_REQUEST_MINIMIZE,
	FM_REQUEST_ZOOM,
	FM_REQUEST_CLOSE,
	FM_REQUEST_CONTEXT,
	FM_REQUEST_DRAG_OUT,
	FM_REQUEST_DROP,
	FM_REQUEST_DROP_ASK,
	FM_REQUEST_DROP_CANCEL,
	FM_REQUEST_DEVICE_MOUNT,
	FM_REQUEST_DEVICE_EJECT
};

/* How many rows a context menu has at most, and the longest label. */
#define FM_CONTEXT_ROWS		64
#define FM_CONTEXT_LABEL	128

/* Where a context menu was asked for: on items, on the empty part of a folder, on a place of the sidebar. */
#define FM_CONTEXT_ITEMS	0U
#define FM_CONTEXT_EMPTY	1U
#define FM_CONTEXT_PLACE	2U
#define FM_CONTEXT_DROP		3U

/* What a drag of items is over (ui-drag.c): nothing that takes them, a folder, the Trash. */
#define FM_DRAG_NONE		0U
#define FM_DRAG_FOLDER		1U
#define FM_DRAG_TRASH		3U

/* Also: the Favorites' title (the dragged folders are added), and a favorite that a dragged favorite goes to. */
#define FM_DRAG_FAVORITES	4U
#define FM_DRAG_REORDER		5U

/* The side of the picture the compositor shows of the dragged items (fm_drag_picture), in units. */
#define FM_DRAG_PICTURE		80

/* The kinds of a context menu's row. */
#define FM_ROW_ITEM		0U
#define FM_ROW_LINE		1U
#define FM_ROW_CHECK		2U
#define FM_ROW_SUBMENU		4U

/*
 * One row of a context menu: its number (from 1), the submenu it is in
 * (0 for the top level), its kind, its label, the action it carries out,
 * and whether it can be chosen and is checked.
 */
struct fm_context_row {
	unsigned id;
	unsigned parent;
	unsigned kind;
	char label[FM_CONTEXT_LABEL];
	unsigned action;
	int enabled;
	int checked;
};

/*
 * A context menu worked out for a right press (fm_ui_context): its rows,
 * in order.  menu.c hands it to the compositor, which shows it at the press.
 */
struct fm_context {
	unsigned count;
	struct fm_context_row rows[FM_CONTEXT_ROWS];
};

/*
 * What the menus show of the window's state: which items do something now,
 * which are checked, and the names of the variable items (the ways to open
 * the selection).  menu.c sends it to the compositor when it differs
 * from what the menus show.
 */
struct fm_menu_state {
	int selection;
	int folder;
	int trash;
	int field;
	int can_paste;
	int can_undo;
	int can_redo;
	int can_back;
	int can_forward;
	int can_enclose;
	unsigned view;
	unsigned sort;
	unsigned columns;
	int sidebar;
	int preview;
	int hidden;
	int tabs;
	int opener_count;
	char openers[FM_OPENERS][OW_NAME];
	int user_default;
	int extractable;	/* everything selected is an archive Files can extract */
};

/*
 * The controls of the window's titlebar (drawn by the compositor):
 */
enum fm_control {
	FM_CONTROL_NONE,
	FM_CONTROL_BACK,
	FM_CONTROL_FORWARD,
	FM_CONTROL_HOME,
	FM_CONTROL_PATH,
	FM_CONTROL_SEARCH,
	FM_CONTROL_ICONS,
	FM_CONTROL_LIST,
	FM_CONTROL_PREVIEW,
	FM_CONTROL_PROGRESS
};

/* The bytes of a titlebar's text with its NUL (the compositor takes 1023), and of a path's part. */
#define FM_TITLEBAR_TEXT	1024
#define FM_TITLEBAR_PART	65

/* The most folders the path's field suggests at once. */
#define FM_SUGGESTIONS		12

/* The progress control's value while nothing runs (it is then not in the titlebar). */
#define FM_TITLEBAR_NO_PROGRESS	(-1)

/*
 * What the titlebar shows of the window's state: whether the history can
 * go back and forward, the parts of the path shown (each cut to
 * FM_TITLEBAR_PART bytes on a character's boundary), the folder the path's
 * field starts from (Ctrl+L), the query of the search shown, the view,
 * the preview, the share done of the running operations in thousandths
 * (FM_TITLEBAR_NO_PROGRESS when none run), and the text control the
 * window last asked to give the keyboard to (FM_CONTROL_SEARCH or
 * FM_CONTROL_PATH) with the count of such requests, and the folders the
 * path's field suggests (each a label and the text it puts in
 * the field) with the count of the lists made.  titlebar.c sends it to
 * the compositor when it differs from what the titlebar shows.
 */
struct fm_titlebar_state {
	int can_back;
	int can_forward;
	int part_count;
	char parts[FM_CRUMBS][FM_TITLEBAR_PART];
	char path[FM_TITLEBAR_TEXT];
	char query[FM_TITLEBAR_TEXT];
	unsigned view;
	int preview;
	int progress;
	unsigned focus;
	unsigned focus_serial;
	unsigned suggest_serial;
	int suggest_count;
	char suggest_labels[FM_SUGGESTIONS][FM_NAME_MAX];
	char suggest_texts[FM_SUGGESTIONS][FM_TITLEBAR_TEXT];
};

/*
 * What the titlebar tells the window.
 */
enum fm_titlebar_kind {
	FM_TITLEBAR_ACTIVATED,
	FM_TITLEBAR_CHANGED,
	FM_TITLEBAR_DONE
};

/*
 * One thing done with the titlebar: a control chosen (with the path's part
 * for the path), a text control's text as typed, or its editing ended
 * (how: KL_TEXT_SUBMITTED, _CANCELLED or _LEFT), with its text.
 */
struct fm_titlebar_event {
	unsigned kind;
	uint32_t id;
	uint32_t detail;
	char text[FM_TITLEBAR_TEXT];
};

/*
 * The cards of text the Help menu shows over the window.
 */
enum fm_help {
	FM_HELP_NONE,
	FM_HELP_GUIDE,
	FM_HELP_SHORTCUTS,
	FM_HELP_ABOUT
};

struct fm_cloud;
struct fm_servers;

/*
 * The file manager of one window: its settings, its tabs, what the last
 * frame drew and what the pointer and the keyboard are doing.
 *
 * One lives for the whole run.  The tabs are allocated (each holds its
 * history) and freed with the app.
 */
/*
 * The extraction of archives (extract.c): one child process extracts one
 * archive into the folder made for it, and the other archives wait their
 * turn.
 */
struct fm_extract {
	char *waiting[FM_EXTRACT_QUEUE];	/* the archives still to extract, oldest first */
	int waiting_count;
	struct kl_process *process;		/* the program at work, NULL when none is */
	char archive[FM_PATH_MAX];
	char folder[FM_PATH_MAX];		/* the folder made for it */
	unsigned long lines;			/* the items the program named so far */
	unsigned long errors;			/* its lines of errors so far */
	uint64_t drawn_at;			/* when the progress was last drawn */
	int stopping;				/* the user gave it up */
};

struct fm_app {
	/*
	 * The fonts, the window's size in units, the time of the input being
	 * handled, and whether a new frame is due.
	 */
	struct kl_text *text;
	int width;
	int height;
	uint64_t now;
	time_t wall;
	long hours;	/* the part of the day the window was last drawn in (fm_home_hours) */
	int dirty;
	int focused;

	/*
	 * A change of the lit region or of a rubber band alone:
	 * the next frame is drawn only within the damage parts,
	 * clipped to each in turn (fm_ui_damage adds to them), the rest keeping
	 * the last frame's pixels.  damage_pending is how many parts there are
	 * (0 for none); two regions far apart stay two parts, so the space
	 * between them is not drawn.  Any other change (dirty) draws everything.
	 */
	int damage_pending;
	struct kl_rect damage[FM_DAMAGE_PARTS];

	/*
	 * What the last frame drawn changed: frame_partial when it
	 * was drawn by parts, which frame_part holds all of (empty when no
	 * part changed); the frame is then shown by that part alone
	 * (kl_window_present_part).  0 for a frame drawn whole.
	 */
	int frame_partial;
	struct kl_rect frame_part;

	/*
	 * The parts themselves of a window's frame drawn by parts,
	 * which it is shown by (kl_window_present_parts); 0 when the frame is
	 * shown by frame_part (the desktop's frames, which keep only the box).
	 */
	unsigned frame_part_count;
	struct kl_rect frame_parts[FM_DAMAGE_PARTS];

	/*
	 * Whether the window is glass: the compositor draws frosted glass under the
	 * panels and shows the desktop between them, so the frame leaves its
	 * ground clear and tints the panels only lightly.  Set once, before the
	 * first frame, when the compositor can show the window see-through.
	 */
	int glass;

	/*
	 * The desktop mode (files --desktop): the icons of the tab's
	 * folder (the user's desktop folder) on the compositor's desktop surface instead of the
	 * window, and their places, the saved places and the pointer's state
	 * (ui-desktop.c, desktop-layout.c).
	 */
	int desktop;
	struct fm_desktop desk;

	/*
	 * The mark of the user's directories' file as it was last looked at
	 * (desktop-folder.c): dirs_seen 0 before the first look, 1 after it, -1
	 * for a desktop started on a folder of its own, which follows nothing;
	 * dirs_modified, dirs_size and dirs_inode are zero without the file.
	 * dirs_pending is 1 while the desktop waits for what the user is doing
	 * to end before it changes to the folder the file names now.
	 */
	int dirs_seen;
	struct timespec dirs_modified;
	off_t dirs_size;
	ino_t dirs_inode;
	int dirs_pending;

	/* The user's home folder, and the name the Home page greets (the display name). */
	char home[FM_PATH_MAX];
	char user[64];

	/*
	 * The space left on the home's file system as the desktop last read it
	 * (via libkeiland's kl_system_machine file systems; Files does
	 * not look at the system's mounts itself): whether it is known, the
	 * bytes, and whether Today wants a new reading (the main loop asks the
	 * desktop and clears it).
	 */
	int home_free_known;
	uint64_t home_free;
	int home_free_wanted;

	/* How folders are shown. */
	unsigned view;
	unsigned sort;
	int sort_reverse;
	int show_sidebar;
	int show_preview;
	int show_hidden;
	unsigned columns;

	/* User-resizable sidebar pane state (ui-panes.c). */
	struct pn_panes panes;

	/*
	 * The list view's columns' widths the user dragged (0 for a
	 * column's own width), kept while Files runs; a drag of the edge before
	 * a column (its index, -1 for none), where it started, and the widths
	 * of the columns on either side of the edge then.
	 */
	int column_widths[FM_COLUMN_COUNT];
	int column_drag;
	int column_drag_x;
	int column_drag_left;
	int column_drag_right;

	/*
	 * The removable device a mount or an eject was asked for
	 * (FM_REQUEST_DEVICE_*), and the one to be opened once the
	 * desktop says it is mounted.
	 */
	char device_asked[64];
	char device_open[64];
	/* The device whose mount is being asked about (FM_DIALOG_MOUNT). */
	char device_confirm[64];

	/* Whether the devices' rows and Today's cards were logged since the list changed (for the tests). */
	int device_rows_logged;
	int device_cards_logged;

	/* The sidebar and the tabs. */
	struct fm_places places;
	struct fm_tab *tabs[FM_TABS];
	int tab_count;
	int tab_index;

	/* The last frame's panels and clickable regions. */
	struct fm_layout layout;
	struct fm_hit hits[FM_HITS];
	int hit_count;

	/* The pointer: where it is, the region under it, and the press in progress. */
	int pointer_x;
	int pointer_y;
	int pointer_inside;
	unsigned hover_kind;
	int hover_index;

	/*
	 * The region lit when the last frame was drawn, and whether the region
	 * under the pointer changed since: a frame draws the
	 * region lit then and the one lit now (fm_input_hover_settle), not the
	 * regions the pointer crossed while the frame before was being drawn.
	 */
	unsigned drawn_hover_kind;
	int drawn_hover_index;
	int hover_moved;
	unsigned press_kind;
	int press_index;
	int pressing;

	/* The card or row of the Today page the keyboard is on (FM_HIT_NONE for none). */
	unsigned home_key_kind;
	int home_key_index;

	/* The last click, which a second one soon after on the same region makes a double click. */
	uint64_t click_time;
	unsigned click_kind;
	int click_index;

	/* The second press opens only on release; movement spends it as a drag. */
	int press_open;

	/* The modifiers held. */
	uint32_t modifiers;

	/*
	 * Where typing goes, and the location field (Ctrl+L); the titlebar's
	 * text control the window last asked for the keyboard for, and how many
	 * times it asked (fm_titlebar_state).
	 */
	unsigned focus;
	struct fm_field location;
	unsigned control_focus;
	unsigned control_focus_serial;

	/* A rubber band being dragged over the items: its corners in the items' coordinates (scroll included). */
	int band;
	int band_x0;
	int band_y0;
	int band_x1;
	int band_y1;

	/*
	 * A drag of the selected items (ui-drag.c): where the left press was;
	 * a press on a selected item leaves its selection change for the
	 * release (press_deferred, with the modifiers of the press) so that the
	 * whole selection can be dragged; whether the drag has started, how many
	 * items it carries (or the favorite dragged in the sidebar, else -1),
	 * and its target (FM_DRAG_*) with the region under the pointer and the
	 * folder it stands for.
	 */
	int press_x;
	int press_y;
	int press_deferred;
	uint32_t press_deferred_modifiers;
	int drag;
	size_t drag_count;
	int drag_place;
	unsigned drag_target;
	unsigned drag_hit_kind;
	int drag_hit_index;
	char drag_folder[FM_PATH_MAX];

	/*
	 * Spring-loaded folders and the scroll at the edges under a drag.
	 * A folder the drag rests on opens after a
	 * moment, which changes the listing and its selection, so a drag keeps
	 * the paths it started with (drag_paths, drag_path_count, freed at its
	 * end) and the folder they came from (drag_source, whose items are no
	 * target).  spring_ms is when the drag came to rest on a folder that
	 * springs (0 for none); edge_ms is when the content last scrolled under
	 * the drag at an edge (0 when it did not); drag_wait_ms is the time to
	 * the next of these steps (-1 for none), for the loop's sleep.  The
	 * times are fm_ui_tick's (app->now).
	 */
	char **drag_paths;
	size_t drag_path_count;
	char drag_source[FM_PATH_MAX];
	uint64_t spring_ms;
	uint64_t edge_ms;
	int drag_wait_ms;

	/*
	 * Drag and drop with other windows: whether the dragged
	 * items left the window (the compositor carries them from then on).  A drop
	 * coming in: whether one is over the window, whether it is this
	 * window's own drag, whether it carries file names, where it is, the
	 * part of the titlebar's path it is over (-1 for none), the action
	 * the compositor chose (FM_DND_*), whether the Wayland side must answer a
	 * changed target, and the folder and operation (FM_TASK_*) of a drop
	 * made (FM_REQUEST_DROP).  Its target is drag_target and drag_folder.
	 */
	int drag_outside;
	int drop_active;
	int drop_self;
	int drop_files;
	int drop_x;
	int drop_y;
	int drop_part;
	uint32_t drop_action;
	int drop_answer;
	char drop_folder[FM_PATH_MAX];
	unsigned drop_operation;	/* FM_TASK_DROP when nobody chose */

	/*
	 * What a drag over the window carries that it takes
	 * (KL_DROP_*), and whether it is a picture or text without file
	 * names, which the desktop takes as a new file.
	 */
	unsigned drop_kinds;
	int drop_content;

	/* Whether a drop dropped with "ask" waits for its choice in the context menu. */
	int drop_asking;

	/* What was typed to find an item by its name, and when it was typed last. */
	char typed[64];
	size_t typed_length;
	uint64_t typed_at;

	/* A short message in the status pill, and until when it shows (room for a translation's longer words). */
	char message[512];
	uint64_t message_until;

	/* The tasks running, oldest first, whether their list is open, and when their progress was last drawn. */
	struct fm_task *tasks[FM_TASKS];
	int task_count;
	int show_tasks;
	uint64_t task_drawn_at;

	/* The archives being extracted (extract.c). */
	struct fm_extract extract;

	/* The undo and redo histories. */
	struct fm_undo undo;

	/*
	 * The scale the window is drawn at, in 96ths (0 is KL_SCALE_BASE):
	 * the widgets' input takes it, so that the caret they tell the input
	 * method is in the window's pixels.  The main loop sets it with the
	 * canvas.
	 */
	unsigned scale;

	/*
	 * libkeiland's widgets' input (ui-widgets.c), and the name
	 * being changed: libkeiland's field in it (rename.c), what
	 * its last frame did
	 * (KL_FIELD_*), where it was drawn (window units; shown 0 until it
	 * is), and the item's path.
	 */
	struct kl_field rename;
	struct kl_ui *ui;
	unsigned rename_flags;
	struct kl_rect rename_rect;
	int rename_shown;
	char rename_path[FM_PATH_MAX];

	/*
	 * Whether the recent list was stopped when Recents was read last
	 * (Settings' "Keep recent items" off): its empty view then
	 * says so and where to turn it on.
	 */
	int recents_off;

	/* A question being asked (FM_DIALOG_*), and the paths it is about. */
	unsigned dialog;
	char **dialog_paths;
	size_t dialog_count;

	/*
	 * A copy or a move held back while the names its destination already
	 * has are asked about (FM_DIALOG_COLLISION): the task, the source being
	 * asked about, and whether the next answer is for all the rest.  The
	 * task is queued once every such source has its answer.
	 */
	struct fm_task *collision_task;
	size_t collision_index;
	int collision_all;
	int collision_forever;

	/* What the last look found of the source asked about: two folders, an item another source gives its name, how many names are taken from it on; and the look on its way (NULL for none). */
	int collision_merge;
	int collision_doubled;
	size_t collision_left;
	struct fm_work *collision_look;

	/* The threads that read folders for the window. */
	struct fm_work_pool *work;

	/* The thread that carries the operations out, apart from the readings. */
	struct fm_work_pool *operations;

	/* Which words about the shown folder's wait the last frame was asked for: 0 none, 1 loading, 2 still waiting. */
	int waited_stage;

	/* The paths to select once the folder is read again (a finished task's outcome). */
	char **select_paths;
	size_t select_count;

	/* Whether the first place shown may be a file, whose folder is meant then. */
	int starting;

	/* Whether the next frame scrolls the item with the cursor into sight (the items selected so may be far down). */
	int show_cursor;

	/* The search: the field, when it was last typed in (0 when the search is up to date), the scope, the folder it was started from, and the walk. */
	struct fm_field search_field;
	uint64_t search_typed_at;

	/*
	 * The path's field's suggestions: when it was last typed
	 * in (0 when its suggestions are up to date), and the folders it
	 * suggests (a label and the text it puts in the field each), made a
	 * second after the typing stops; suggest_serial counts the lists made,
	 * so that the titlebar sends each once.
	 */
	uint64_t location_typed_at;
	unsigned suggest_serial;
	int suggest_count;
	char suggest_labels[FM_SUGGESTIONS][FM_NAME_MAX];
	char suggest_texts[FM_SUGGESTIONS][FM_TITLEBAR_TEXT];

	/* The search for the folders the typed path may mean (NULL for none). */
	struct fm_work *suggesting;

	unsigned search_scope;
	char search_folder[FM_PATH_MAX];
	struct fm_search search;

	/* How far the sidebar is scrolled (when its places do not fit). */
	int sidebar_scroll;

	/*
	 * The dashboard: what it shows, the hero's picture as read and as
	 * scaled for the card, whether it was asked for, and whether its child
	 * is still making it (the window does not wait for it).
	 */
	struct fm_dashboard dashboard;
	struct kl_image hero_source;
	struct kl_image hero;
	int hero_tried;
	int hero_pending;
	char wallpaper[FM_PATH_MAX];

	/*
	 * The thumbnails: the kept ones, the clock their use is ordered by, and
	 * the files asked for next, as many as are made at once, the first
	 * first (an empty path ends the list).
	 */
	struct fm_thumb thumbs[FM_THUMBS];
	uint64_t thumb_clock;
	char thumb_wanted[FM_THUMB_MAKERS][FM_PATH_MAX];
	time_t thumb_wanted_modified[FM_THUMB_MAKERS];

	/* The folders of the shown listing asked for their item counts and not yet counted (copies of their paths). */
	char *count_wanted[FM_COUNTS];
	unsigned count_wanted_count;

	/* What was read of the file the preview and Quick Look show, and whether Quick Look is open. */
	struct fm_peek peek;
	int quicklook;

	/* The information card (Get Info): whether it is open, and what it shows. */
	int info_open;
	struct fm_info info;

	/* The Help card shown (FM_HELP_NONE when none), and what the Wayland side is asked to do next. */
	unsigned help;
	unsigned request;

	/*
	 * The folder a new window is to show (FM_REQUEST_NEW_WINDOW), set by
	 * Open in New Window and emptied when the window is started; empty
	 * means the folder this window shows (New Window, Ctrl+N).
	 */
	char new_window_folder[FM_PATH_MAX];

	/*
	 * The last right press, for its context menu (FM_REQUEST_CONTEXT):
	 * where in the window, on what (FM_CONTEXT_*), and the sidebar's place
	 * pressed (-1 for none), which the place's actions work on.
	 */
	int context_x;
	int context_y;
	unsigned context_where;
	int context_place;

	/* The ways to open the selection the menus last showed, kept for the file they were read for (its path and time). */
	struct ow_way menu_openers[FM_OPENERS];
	int menu_opener_count;
	char menu_openers_path[FM_PATH_MAX];
	time_t menu_openers_modified;

	/* Whether the user chose the default of that file's type (Always Open With), kept with its ways. */
	int menu_user_default;

	/* The cloud sync daemon connection and cached folder marks (cloud.c). */
	struct fm_cloud *cloud;
	void (*cloud_wake)(void *context);
	void *cloud_wake_context;
	int (*cloud_inside)(const struct fm_app *app, const char *path);
	int (*cloud_trash)(struct fm_app *app, char *const *paths, size_t count);
	/* The part that watches the servers of Remote Files (servers.c); NULL without it. */
	struct fm_servers *servers;
	/* What is asked of a server's row (enum fm_server_act), by its index in places.servers; NULL without that part. */
	void (*server_act)(struct fm_app *app, int index, unsigned act);
};

/*
 * The questions the window asks before an action that cannot be undone.
 */
enum fm_dialog {
	FM_DIALOG_NONE,
	FM_DIALOG_DELETE,
	FM_DIALOG_EMPTY_TRASH,
	FM_DIALOG_COLLISION,
	FM_DIALOG_MOUNT,
	FM_DIALOG_CLEAR_RECENTS,
	FM_DIALOG_DELETE_SERVER
};

/* The indexes of the buttons (FM_HIT_BUTTON) the frame records. */
#define FM_BUTTON_CANCEL	0
#define FM_BUTTON_CONFIRM	1
#define FM_BUTTON_PUT_BACK	10
#define FM_BUTTON_EMPTY_TRASH	11
#define FM_BUTTON_LOOK_CLOSE	12
#define FM_BUTTON_INFO_CLOSE	13
#define FM_BUTTON_INFO_CHECKSUM	14
#define FM_BUTTON_HELP_CLOSE	15
#define FM_BUTTON_REPLACE	16
#define FM_BUTTON_SKIP		17
#define FM_BUTTON_KEEP_BOTH	18
#define FM_BUTTON_APPLY_ALL	19
#define FM_BUTTON_MERGE		20
#define FM_BUTTON_CLEAR_RECENTS	21
#define FM_BUTTON_CLOUD_DOWNLOAD 22
#define FM_BUTTON_EXTRACT_CANCEL 23
#define FM_BUTTON_LOCAL_DESKTOP	24
#define FM_BUTTON_TASK_CANCEL	100
#define FM_BUTTON_OPENER	180

/* The indexes of the regions over the window (FM_HIT_OVERLAY): a card that takes clicks, and the dimmed grounds of Quick Look, the information and Help. */
#define FM_OVERLAY_CARD		0
#define FM_OVERLAY_LOOK_GROUND	1
#define FM_OVERLAY_INFO_GROUND	2
#define FM_OVERLAY_HELP_GROUND	3
#define FM_BUTTON_REMOVE_PLACE	200
#define FM_BUTTON_EJECT_PLACE	300

/* The interface (ui.c). */
int fm_app_init(struct fm_app *app, struct kl_text *text, const char *start);
void fm_app_release(struct fm_app *app);
void fm_ui_event(struct fm_app *app, const struct fm_event *event);
void fm_ui_tick(struct fm_app *app, uint64_t now);
void fm_ui_draw(struct fm_app *app, struct kl_canvas *canvas);
void fm_ui_damage(struct fm_app *app, const struct kl_rect *rect);
void fm_ui_frame_part(struct fm_app *app, const struct kl_rect *rect, int margin);
int fm_ui_pixels(const struct kl_canvas *canvas, int units);
int fm_ui_hit_rect(const struct fm_app *app, unsigned kind, int index, struct kl_rect *rect);

/* What the resizable panes did with a touch event (bits, ui-panes.c). */
#define FM_PANES_TOOK		1U
#define FM_PANES_STOLE		2U

struct fm_touch_event;

/* The resizable sidebar gap (ui-panes.c). */
void fm_panes_draw(struct fm_app *app, struct kl_canvas *canvas);
int fm_panes_event(struct fm_app *app, const struct fm_event *event);
unsigned fm_panes_touch(struct fm_app *app, const struct fm_touch_event *event, int scrolls);
void fm_panes_cancel(struct fm_app *app);
void fm_panes_drawn(struct fm_app *app, uint64_t started_us, uint64_t ended_us, int whole);

/* The desktop's icons and their input (ui-desktop.c). */
void fm_desktop_draw(struct fm_app *app, struct kl_canvas *canvas);

/* The desktop's folder followed from the user's directories' file, and the wait for an account's folder (desktop-folder.c). */
void fm_desktop_folder_begin(struct fm_app *app);	/* desktop: once, after app->desktop is set */
void fm_desktop_folder_tick(struct fm_app *app, int look);	/* look: 1 at the two-second check */
uint64_t fm_desktop_folder_due(const struct fm_app *app);	/* UINT64_MAX: nothing timed */
int fm_desktop_folder_draw(struct fm_app *app, struct kl_canvas *canvas);	/* 1: the folder is waited for, and the frame is done but for the overlay */
int fm_desktop_folder_event(struct fm_app *app, const struct fm_event *event);	/* 1: taken, the folder is waited for */
void fm_desktop_repaint(struct fm_desktop *desk);
void fm_desktop_event(struct fm_app *app, const struct fm_event *event);
void fm_desktop_open_selected(struct fm_app *app);
int fm_desktop_item_at(struct fm_app *app, int x, int y);

/* The desktop's drag of items and the drops on it (ui-desktop-drag.c). */
void fm_desktop_drag_press(struct fm_app *app, int index, int x, int y);
int fm_desktop_drag_motion(struct fm_app *app, int x, int y);
void fm_desktop_drag_release(struct fm_app *app);
void fm_desktop_drop_event(struct fm_app *app, const struct fm_event *event);
void fm_desktop_drop_draw(struct fm_app *app, struct kl_canvas *canvas);
int fm_desktop_drop_place(struct fm_app *app);
void fm_desktop_dropped(struct fm_app *app, char *const *paths, size_t count);

/* The desktop's context menus' actions and its keys for the file operations (ui-desktop-actions.c). */
void fm_desktop_action(struct fm_app *app, unsigned action);
int fm_desktop_operation_key(struct fm_app *app, const struct fm_event *event);
void fm_desktop_set_wallpaper(const char *path);
void fm_desktop_rename_end(struct fm_app *app, int commit);
int fm_desktop_can_change_wallpaper(void);

/* The desktop's grid and its layout file (desktop-layout.c). */
void fm_desktop_grid(int width, int height, int *columns, int *rows);
int fm_desktop_cell_rect(int column, int row, int width, int height, struct kl_rect *rect);
int fm_desktop_cell_at(int x, int y, int width, int height, int *column, int *row);
void fm_desktop_arrange(const char *const *names, size_t count, const struct fm_desktop_saved *saved, size_t saved_count, int width, int height, struct fm_desktop_place *places);

/* An item's name as the desktop shows it under its icon: one or two lines, the middle left out of a longer one (desktop-layout.c). */
#define FM_DESKTOP_LABEL_MAX	256U
void fm_desktop_label(struct kl_text *text, const char *name, int width, unsigned pixels, char *first, char *second);
int fm_desktop_layout_path(const struct fm_desktop *desk, char *path, size_t size);
int fm_desktop_layout_read(const char *path, struct fm_desktop_saved **saved, size_t *count);
int fm_desktop_layout_write(const char *path, const struct fm_desktop_saved *saved, size_t count);
int fm_desktop_layout_set(struct fm_desktop *desk, const char *name, int column, int row);
void fm_desktop_layout_prune(struct fm_desktop *desk, const char *const *names, size_t count);
int fm_desktop_clean_up(struct fm_desktop *desk);
int fm_desktop_layout_rename(struct fm_desktop *desk, const char *old_name, const char *new_name);
int fm_desktop_remember(struct fm_desktop *desk, const char *const *names, size_t count);
void fm_desktop_release(struct fm_desktop *desk);
void fm_ui_hit(struct fm_app *app, const struct kl_rect *rect, unsigned kind, int index);
size_t fm_ui_panels(struct fm_app *app, struct fm_panel *panels, size_t capacity);
struct fm_tab *fm_ui_tab(struct fm_app *app);
void fm_ui_go(struct fm_app *app, const struct fm_location *location);
void fm_log(const char *format, ...);
int fm_ui_crumbs(struct fm_app *app, struct fm_crumb *crumbs, int capacity);
void fm_ui_reload(struct fm_app *app, struct fm_tab *tab);

/* Gives up what a tab reads and empties its listing, before the tab goes elsewhere or closes. */
void fm_ui_unread(struct fm_tab *tab);

/* Tells how long the shown place has kept the user waiting for its first listing, in milliseconds; 0 when it does not. */
uint64_t fm_ui_waited(struct fm_app *app);

/* Drops the paths to select once a folder is read. */
void fm_ui_select_drop(struct fm_app *app);
void fm_ui_back(struct fm_app *app);
void fm_ui_forward(struct fm_app *app);
void fm_ui_open(struct fm_app *app, int index);
void fm_ui_message(struct fm_app *app, const char *message);
void fm_ui_message_typed(struct fm_app *app, const char *pattern, const char *typed);
int fm_ui_wait(struct fm_app *app);
int fm_ui_due(struct fm_app *app, uint64_t now);

/* The pointer and the keyboard (ui-input.c). */
void fm_input_motion(struct fm_app *app, const struct fm_event *event);
void fm_input_leave(struct fm_app *app);
void fm_input_hover_settle(struct fm_app *app);
void fm_input_button(struct fm_app *app, const struct fm_event *event);
void fm_input_scroll(struct fm_app *app, int amount);

/* The content's overlay scroll bar (ui-scrollbar.c). */
void fm_scrollbar_moved(struct fm_app *app);
int fm_scrollbar_motion(struct fm_app *app, int x, int y);
int fm_scrollbar_press(struct fm_app *app, int x, int y);
int fm_scrollbar_release(struct fm_app *app);
void fm_scrollbar_leave(struct fm_app *app);
void fm_scrollbar_draw(struct fm_app *app, struct kl_canvas *canvas);
int fm_scrollbar_busy(struct fm_app *app);
void fm_input_key(struct fm_app *app, const struct fm_event *event);
int fm_input_hit_at(struct fm_app *app, int x, int y, unsigned *kind, int *index);
void fm_input_sort_by(struct fm_app *app, unsigned sort, int reverse);
void fm_input_open_selection(struct fm_app *app);
void fm_input_enclosing(struct fm_app *app);
void fm_input_location(struct fm_app *app);
void fm_input_location_go(struct fm_app *app);
/* Shows the path's field's suggestions and looks for new ones; forgets the ones being looked for (suggest.c). */
void fm_location_tick(struct fm_app *app);
void fm_location_unsuggest(struct fm_app *app);

/* The content panel and the icon view (ui-grid.c). */
void fm_grid_draw(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *area);
void fm_grid_entry_icon(struct fm_app *app, struct kl_canvas *canvas, const struct fm_entry *entry, float x, float y, float size);
void fm_view_item_rect(struct fm_app *app, int index, struct kl_rect *rect);

/* The list view (ui-list.c). */
void fm_list_draw(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *inner);
void fm_time_text(time_t when, time_t now, char *text, size_t size);
int fm_list_sort_at(struct fm_app *app, int index);
void fm_list_edge_press(struct fm_app *app, int column, int x);
int fm_list_edge_motion(struct fm_app *app, int x);
int fm_list_edge_release(struct fm_app *app);
void fm_list_widths_load(struct fm_app *app);

/* The text fields (ui-field.c). */
char fm_key_character(uint32_t key, uint32_t modifiers);
void fm_field_set(struct fm_field *field, const char *text);
void fm_field_select(struct fm_field *field, size_t start, size_t end);
unsigned fm_field_key(struct fm_field *field, uint32_t key, uint32_t modifiers);
void fm_field_insert(struct fm_field *field, const char *text, size_t length);
int fm_widgets_begin(struct fm_app *app);
void fm_widgets_end(struct fm_app *app);
void fm_widgets_input(struct fm_app *app, const struct fm_event *event);
void fm_widgets_release(struct fm_app *app);
void fm_style(struct fm_app *app, struct kl_canvas *canvas, struct kl_style *style);
int fm_button_width(struct fm_app *app, const char *label);
void fm_button(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *rect, const char *label, int index, unsigned flags);
void fm_icon_button(struct fm_app *app, struct kl_canvas *canvas, uint32_t id, int index, const struct kl_rect *rect, enum kl_icon icon, int pixels, unsigned flags);

/* files' buttons' IDs among libkeiland's widgets (ui-widgets.c), the button's index after it. */
#define FM_WIDGET_BUTTON	0x20000000U

/* The IDs of files' buttons that are a picture alone: a button's (its FM_BUTTON_* index), and a tab's close button (the tab's index). */
#define FM_WIDGET_ICON		0x30000000U
#define FM_WIDGET_TAB_CLOSE	0x30000001U
int fm_rename_start(struct fm_app *app, const char *name, size_t stem);
void fm_rename_select_all(struct fm_app *app);
int fm_rename_input(struct fm_app *app, const struct fm_event *event);
void fm_rename_draw(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *rect);
int fm_rename_hit(const struct fm_app *app, int x, int y);
void fm_rename_take(struct fm_app *app);
void fm_field_draw(struct fm_app *app, struct kl_canvas *canvas, const struct fm_field *field, const struct kl_rect *rect, unsigned pixels, const char *placeholder);

/* The search (search.c). */
void fm_search_start(struct fm_search *search, const char *query, const char *base, int hidden);
int fm_search_step(struct fm_search *search, struct fm_listing *listing, uint64_t budget_ms);
void fm_search_stop(struct fm_search *search);

/* Today, the dashboard (ui-home.c). */
void fm_home_gather(struct fm_app *app);
void fm_home_summary(struct fm_app *app);
int fm_home_stale(const struct fm_app *app);

/* Numbers the part of a day a time lies in (the morning, the afternoon, the evening); another day's are other numbers. */
long fm_home_hours(time_t when);
void fm_home_folder_opened(const char *folder);
void fm_home_draw(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *inner);
int fm_home_tick(struct fm_app *app);
void fm_mark_draw(struct kl_canvas *canvas, int x, int y, unsigned units, float opacity);
void fm_home_click(struct fm_app *app, unsigned kind, int index, int double_click);
int fm_home_key(struct fm_app *app, const struct fm_event *event);
void fm_home_key_clear(struct fm_app *app);

/* The places that are not one folder and the search field (ui-search.c). */
void fm_search_focus(struct fm_app *app);
void fm_search_key(struct fm_app *app, const struct fm_event *event);
void fm_search_cancel(struct fm_app *app);
void fm_search_tick(struct fm_app *app);
void fm_search_scope(struct fm_app *app, unsigned scope);
void fm_search_load(struct fm_app *app, struct fm_tab *tab);
void fm_recent_add(const char *path);

/* The file operations (actions.c). */
void fm_action_copy(struct fm_app *app, int cut);
void fm_action_paste(struct fm_app *app);
void fm_action_duplicate(struct fm_app *app);
void fm_action_trash(struct fm_app *app);
/* Throws paths away: a server's are asked about and deleted for good, a cloud's go to the service's trash, the others to a trash of this computer. */
void fm_action_trash_paths(struct fm_app *app, char *const *paths, size_t count);
int fm_action_trash_fallback(struct fm_app *app, char *const *paths, size_t count);
void fm_action_delete(struct fm_app *app);
void fm_action_empty_trash(struct fm_app *app);
void fm_action_clear_recents(struct fm_app *app);
void fm_action_confirm(struct fm_app *app, int confirmed);
void fm_action_put_back(struct fm_app *app);
void fm_action_new_folder(struct fm_app *app);
void fm_action_extracted(struct fm_app *app, const char *folder);
void fm_action_rename_begin(struct fm_app *app);
void fm_action_rename_end(struct fm_app *app, int commit);
void fm_action_undo(struct fm_app *app, int redo);
void fm_action_cancel_task(struct fm_app *app, int index);
void fm_action_add_favorite(struct fm_app *app);
int fm_action_transfer(struct fm_app *app, unsigned kind, char *const *paths, size_t count, const char *destination);
void fm_action_collision(struct fm_app *app, unsigned answer);
void fm_action_collision_cancel(struct fm_app *app);
void fm_action_collision_all(struct fm_app *app);
size_t fm_action_collision_left(const struct fm_app *app);
void fm_action_remove_favorite(struct fm_app *app, int place);
int fm_actions_tick(struct fm_app *app);
void fm_actions_release(struct fm_app *app);
const char *fm_current_folder(struct fm_app *app);
int fm_selected_paths(struct fm_app *app, char ***paths, size_t *count);

/* The dialogs and the tasks' list (ui-overlay.c). */
void fm_overlay_draw(struct fm_app *app, struct kl_canvas *canvas);
void fm_tasks_draw(struct fm_app *app, struct kl_canvas *canvas, int x, int y);
void fm_task_text(const struct fm_task *task, char *text, size_t size);

/* The selection (select.c). */
void fm_select_none(struct fm_tab *tab);
void fm_select_only(struct fm_tab *tab, int index);
void fm_select_toggle(struct fm_tab *tab, int index);
void fm_select_range(struct fm_tab *tab, int from, int to);
void fm_select_all(struct fm_tab *tab);
size_t fm_select_count(struct fm_tab *tab, uint64_t *bytes);
int fm_select_first(struct fm_tab *tab);
int fm_select_find(struct fm_tab *tab, const char *name);

/* The listing of a place (dir.c). */
int fm_dir_read(struct fm_listing *listing, const char *path, int hidden);
void fm_dir_sort(struct fm_listing *listing, unsigned sort, int reverse);
void fm_dir_free(struct fm_listing *listing);
struct fm_entry *fm_dir_add(struct fm_listing *listing, const char *folder, const char *name);
struct fm_entry *fm_dir_add_name(struct fm_listing *listing, const char *folder, const char *name);
size_t fm_dir_refresh(struct fm_listing *listing, size_t first, size_t count);
int fm_dir_count(const char *path, int hidden);
int fm_dir_read_trash(struct fm_listing *listing);
void fm_dir_size_text(uint64_t size, char *text, size_t length);
void fm_dir_items_text(long count, char *text, size_t length);
void fm_owner_text(uid_t uid, gid_t gid, char *text, size_t length);

/* Reads the names and kinds of a folder's items, without asking for their sizes and times (fm_dir_status does). */
int fm_dir_read_names(struct fm_listing *listing, const char *path, int hidden);

/* Asks what one item is now: its size, times, owner and kind.  Returns 0 or an errno value, the item then unchanged but for its kind. */
int fm_dir_status(struct fm_entry *entry);

/* Starts reading a folder away from the window's thread (read.c); NULL when memory runs out. */
struct fm_work *fm_read_start(struct fm_work_pool *pool, const char *path, int hidden);

/* Moves the names of a reading still under way into an empty listing, once; reports 1 when there were some to take. */
int fm_read_names(struct fm_work *work, struct fm_listing *listing);

/* Puts the figures that came since into a listing made by fm_read_names; returns how many items changed. */
size_t fm_read_figures(struct fm_work *work, struct fm_listing *listing);

/* Asks for the item count of a folder of the listing shown, without waiting (counts.c). */
void fm_count_want(struct fm_app *app, const struct fm_entry *entry);

/* Starts counting what was asked for and puts in what came; returns nonzero when a count did. */
int fm_count_tick(struct fm_app *app);

/* Forgets the folders asked about and not yet counted. */
void fm_count_forget(struct fm_app *app);

/* Tells whether an errno value means that a server did not answer. */
int fm_dir_unanswered(int error);

/* Moves what a finished reading read into an empty listing. */
void fm_read_take(struct fm_work *work, struct fm_listing *listing);

/* Starts looking whether a folder, or count of its items from first on, changed since the listing was read. */
struct fm_work *fm_check_start(struct fm_work_pool *pool, const char *path, const struct fm_listing *listing, size_t first, size_t count);

/* Puts what a finished check found into the listing and tells how many items changed; reports 1 when the folder is to be read again. */
int fm_check_take(struct fm_work *work, struct fm_listing *listing, size_t *changed);

/* The file types (mime.c). */
const struct fm_mime *fm_mime_guess(const char *name, mode_t mode);
const struct fm_mime *fm_mime_sniff(const char *path, const struct fm_mime *guess);
kl_color fm_mime_color(unsigned category);
void fm_mime_label(const char *name, char *label, size_t size);
int fm_mime_text(const unsigned char *bytes, size_t length);

/* The pictures and the thumbnails (thumb.c). */
int fm_image_load(const char *path, struct kl_image *image);
int fm_image_thumbnail(const char *path, int side, struct kl_image *thumbnail);
const struct kl_image *fm_thumb_get(struct fm_app *app, const char *path, time_t modified);
int fm_thumb_tick(struct fm_app *app);
int fm_thumb_busy(void);
int fm_thumb_maker_free(void);
void fm_thumb_release(struct fm_app *app);
int fm_picture_begin(unsigned which, const char *path, int width, int height);
int fm_picture_follow(unsigned which, struct kl_image *image, int *error);
void fm_picture_cancel(unsigned which);
int fm_picture_busy(void);
void fm_image_fit(int width, int height, int box_width, int box_height, int *fit_width, int *fit_height);

/* What is read of a file to show it (peek.c). */
void fm_peek_read(struct fm_peek *peek, const struct fm_entry *entry);
void fm_peek_read_entry(struct fm_peek *peek, const struct fm_entry *entry, int sniff);
void fm_peek_picture(struct fm_peek *peek, int side);
int fm_peek_tick(struct fm_peek *peek);
void fm_peek_release(struct fm_peek *peek);

/* The preview pane and Quick Look (ui-preview.c). */
void fm_preview_draw(struct fm_app *app, struct kl_canvas *canvas, const struct kl_rect *area);
void fm_look_draw(struct fm_app *app, struct kl_canvas *canvas);
void fm_look_toggle(struct fm_app *app);
void fm_look_close(struct fm_app *app);
void fm_look_step(struct fm_app *app, int step);
int fm_preview_item(struct fm_app *app);

/* The applications that open files (apps.c). */
int fm_apps_for(const char *path, const struct fm_mime *mime, mode_t mode, struct ow_way *openers, int capacity);
int fm_apps_is_quicklook(const struct ow_way *opener);
int fm_apps_set_default(const char *type, const struct ow_way *opener);
int fm_apps_clear_default(const char *type);
int fm_apps_has_default(const char *type);
void fm_apps_attach(struct kl_app *app, struct kl_window *window);
struct kl_app *fm_apps_application(void);
int fm_apps_is_extract(const struct ow_way *opener);
size_t fm_extract_suffix(const char *name);
int fm_extract_is_archive(const char *path);

/* Extracting archives (extract.c). */
int fm_extract_name(const char *path, char *name, size_t size);
int fm_extract_command(const char *path, const char *folder, const char *argv[8]);
void fm_extract_add(struct fm_app *app, const char *path);
int fm_extract_tick(struct fm_app *app);
void fm_extract_cancel(struct fm_app *app);
void fm_extract_close(struct fm_app *app);
int fm_extract_text(const struct fm_app *app, char *text, size_t size);
int fm_apps_launch(const struct ow_way *opener, const char *path);
int fm_apps_spawn(char *const arguments[]);
int fm_apps_parse_url(const char *data, size_t size, char *out, size_t out_size);
int fm_apps_read_url(const char *path, char *out, size_t out_size);

/* What the information card shows of a file (info.c). */
int fm_info_gather(struct fm_info *info, const char *path);
int fm_info_gather_path(struct fm_info *info, const char *path, int sniff);
int fm_info_checksum_start(struct fm_info *info);
int fm_info_checksum_step(struct fm_info *info, uint64_t budget_ms);
int fm_info_size_add(struct fm_info *info, const char *path);
int fm_info_size_step(struct fm_info *info, uint64_t budget_ms);
void fm_info_release(struct fm_info *info);
void fm_mode_text(mode_t mode, char *text, size_t size);

/* The information card (ui-info.c). */
void fm_info_open(struct fm_app *app);
void fm_info_close(struct fm_app *app);
void fm_info_draw(struct fm_app *app, struct kl_canvas *canvas);
void fm_info_tick(struct fm_app *app);
void fm_info_button(struct fm_app *app, int index);
void fm_open_entry(struct fm_app *app, int index, int opener);
void fm_open_with(struct fm_app *app, const struct ow_way *opener, const char *path);

/* The menus' actions and state (ui-menu.c). */
void fm_ui_action(struct fm_app *app, unsigned action);
void fm_ui_menu_state(struct fm_app *app, struct fm_menu_state *state);
void fm_ui_context(struct fm_app *app, struct fm_context *context);
int fm_ui_context_action(struct fm_app *app, unsigned action);

/* Dragging the selected items within the window (ui-drag.c). */
int fm_drag_motion(struct fm_app *app, int x, int y);
int fm_drag_release(struct fm_app *app);
void fm_drag_cancel(struct fm_app *app);
void fm_drag_draw(struct fm_app *app, struct kl_canvas *canvas);
int fm_drag_picture(struct fm_app *app, uint32_t *pixels);
void fm_drop_event(struct fm_app *app, const struct fm_event *event);
int fm_drag_tick(struct fm_app *app, uint64_t now);

/* The thumbnails kept on disk (thumb-cache.c; written by keiland-preview). */
int fm_thumb_kind(const struct fm_entry *entry);
int fm_thumb_cache_file(const char *path, struct fm_thumb_file *file);
int fm_thumb_cache_load(const struct fm_thumb_file *file, struct kl_image *image);
int fm_thumb_cache_failed(const struct fm_thumb_file *file);
int fm_thumb_cache_trim(unsigned maximum, unsigned keep);
int fm_drop_accepts(const struct fm_app *app);
void fm_drop_perform(struct fm_app *app, char *const *paths, size_t count);

/* The tabs (ui-tabs.c). */
void fm_tabs_new(struct fm_app *app, const struct fm_location *location);
void fm_tabs_duplicate(struct fm_app *app);
void fm_tabs_close(struct fm_app *app, int index);
void fm_tabs_select(struct fm_app *app, int index);
void fm_tabs_step(struct fm_app *app, int step);
int fm_tabs_layout(struct fm_app *app, int top, int left, int right);
void fm_tabs_draw(struct fm_app *app, struct kl_canvas *canvas);

/* The titlebar's state and what is done with it (ui-titlebar.c). */
void fm_ui_titlebar_state(struct fm_app *app, struct fm_titlebar_state *state);
void fm_ui_titlebar(struct fm_app *app, const struct fm_titlebar_event *event);

/* The Help cards (ui-help.c). */
void fm_help_open(struct fm_app *app, unsigned help);
void fm_help_close(struct fm_app *app);
void fm_help_draw(struct fm_app *app, struct kl_canvas *canvas);

/* The sidebar's places (places.c). */
void fm_places_init(struct fm_places *places, const char *home);
void fm_places_set_cloud(struct fm_places *places, const struct fm_cloud_place *clouds, size_t count);
void fm_places_set_servers(struct fm_places *places, const struct fm_server_place *servers, size_t count);
int fm_places_add_favorite(struct fm_places *places, const char *path);
int fm_places_remove_favorite(struct fm_places *places, int removed);
const char *fm_places_usual(const char *path, const char *home);
int fm_places_move_favorite(struct fm_places *places, int moved, int to);
const char *fm_location_name(const struct fm_location *location, const char *home);
int fm_place_is_favorite_folder(const struct fm_place *place);

/* Cloud synchronization state and badges (cloud.c). */
int fm_cloud_begin(struct fm_app *app);
size_t fm_cloud_places(const struct fm_app *app, struct fm_cloud_place *places, size_t capacity);
int fm_cloud_inside(const struct fm_app *app, const char *path);
int fm_cloud_folder(const struct fm_app *app, const struct fm_entry *entry);	/* a folder inside the cloud, not an account's top */
unsigned fm_cloud_mark(const struct fm_app *app, const struct fm_entry *entry);
void fm_cloud_tick(struct fm_app *app);
void fm_cloud_end(struct fm_app *app);
int fm_cloud_away(const struct fm_app *app, const struct fm_entry *entry);
int fm_cloud_path_away(const struct fm_app *app, const char *path);
int fm_cloud_download(struct fm_app *app, const char *path);
int fm_cloud_free(struct fm_app *app, const char *path);
int fm_cloud_details(struct fm_app *app);
int fm_cloud_trash(struct fm_app *app, char *const *paths, size_t count);
const char *fm_cloud_download_error(const struct fm_app *app, const char *path);
void fm_cloud_set_wake(struct fm_app *app, void (*wake)(void *context), void *context);
int fm_cloud_due(const struct fm_app *app, uint64_t now);
void fm_cloud_draw_icon(struct kl_canvas *canvas, float x, float y, float size, kl_color color);
void fm_cloud_draw_badge(struct kl_canvas *canvas, float x, float y, float size, unsigned mark);
void fm_cloud_draw_entry_badge(const struct fm_app *app, struct kl_canvas *canvas, const struct fm_entry *entry, float x, float y, float size);

/* The servers of Remote Files in the sidebar (servers.c), driven by cloud.c's begin, tick and end. */
void fm_servers_begin(struct fm_app *app);
void fm_servers_tick(struct fm_app *app);
void fm_servers_end(struct fm_app *app);

/* The removable devices (devices.c). */
void fm_devices_set(struct fm_app *app, const struct fm_device *list, int count, int blink_all);
float fm_devices_blink(const struct fm_app *app, const struct fm_device *device);
int fm_devices_blinking(const struct fm_app *app);
void fm_devices_mount(struct fm_app *app, int index);
void fm_devices_mount_answer(struct fm_app *app, int confirmed);
const struct fm_device *fm_devices_find(const struct fm_app *app, const char *id);
void fm_devices_eject(struct fm_app *app, int index);

#endif

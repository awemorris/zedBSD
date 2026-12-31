/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Photos' window, view and pictures (photos.h is the library's).
 *
 * The view (view.c) knows nothing of the window or the thread: it shows
 * the thumbnails and the picture the window gives it, lists the photos it
 * wants pictures of, and sets flags for what the window does for it
 * (saving the marks, reading the library again).  The thread (thumbs.c)
 * has keiland-preview make the files' pictures in its sandbox (decode.c),
 * one job at a time, the photo shown whole before the thumbnails.
 */

#ifndef PHOTOS_APP_H
#define PHOTOS_APP_H

#include "photos.h"
#include <keiland/keiland.h>
#include "userland/desktop/panes/panes.h"

/* A thumbnail's side, and the most thumbnails kept at once. */
#define PH_THUMB_SIDE		160
#define PH_THUMBS_KEPT		400U

/* The longest side of the picture of a photo shown whole. */
#define PH_VIEW_SIDE		2048

/* The most thumbnails the view asks for in a frame. */
#define PH_WANTS_MAX		48U

/* How long a photo shows in a slideshow. */
#define PH_SLIDE_US		3000000U

/* The actions of the menu, the keys and the buttons. */
#define PH_ACTION_QUIT		1U
#define PH_ACTION_REFRESH	2U
#define PH_ACTION_FAVORITE	3U
#define PH_ACTION_TURN_LEFT	4U
#define PH_ACTION_TURN_RIGHT	5U
#define PH_ACTION_SLIDESHOW	6U
#define PH_ACTION_BACK		7U
#define PH_ACTION_NEXT		8U
#define PH_ACTION_PREVIOUS	9U
#define PH_ACTION_OPEN		10U
#define PH_ACTION_IMPORT	11U	/* a photo chosen in the file chooser */
#define PH_ACTION_IMPORT_FOLDER	12U	/* the folder of a photo chosen in it */
#define PH_ACTION_IMPORT_PICTURES	15U	/* the home's Pictures folder, without the chooser */
#define PH_ACTION_ALBUM		13U	/* the card that adds the photo to an album */

#define PH_ACTION_DELETE 14U
#define PH_ACTION_SHOW		16U	/* the photo's file shown in Files */
#define PH_ACTION_ZOOM_IN	17U	/* the photo shown whole, about the middle of the window */
#define PH_ACTION_ZOOM_OUT	18U
#define PH_ACTION_FIT		19U
#define PH_ACTION_ALBUM_NEW	20U	/* the card that makes an album */
#define PH_ACTION_ALBUM_RENAME	21U	/* the album shown */
#define PH_ACTION_ALBUM_DELETE	22U	/* the album shown, after a confirmation */
#define PH_ACTION_ALBUM_REMOVE	23U	/* the photos selected taken out of the album shown */

/* What the album card is for: adding photos to an album, making one, or giving one another name. */
#define PH_CARD_ADD		0
#define PH_CARD_NEW		1
#define PH_CARD_RENAME		2

/* What the view has of a photo's thumbnail. */
#define PH_THUMB_NONE		0
#define PH_THUMB_READY		1
#define PH_THUMB_FAILED		2
/* A video: no picture is decoded, its icon and the play mark are drawn. */
#define PH_THUMB_VIDEO		3

/*
 * A photo's thumbnail: what the view has of it, the picture (turned as
 * the photo is), the turns it was made with, and the frame it was last
 * drawn in (the oldest go first when too many are kept).
 */
struct ph_thumb {
	int state;
	struct kl_image image;
	int turns;
	uint64_t drawn;
};

/* The longest message shown, in any language, with its NUL. */
#define PH_MESSAGE_MAX		512U

/*
 * The view's state.
 *
 * What is listed: the list (PH_LIST_*) and its album, the scrolls of the
 * lists and of the grid, the photo chosen in the grid (-1 for none), and
 * the grid's columns as last drawn (for Up and Down).
 *
 * The photos selected (pick.c): a flag for each photo of the library, as
 * many as the thumbnails, and how many are set; where a range starts (-1
 * for none), and whether a tap picks instead of showing a photo whole.
 *
 * The photo shown whole (-1 for the grid), its picture and the turns it
 * was made with (none until the window gives it; failed when it cannot be
 * made), the slideshow and when it goes on.
 *
 * The thumbnails (one a photo), how many are kept and the frames drawn;
 * the photos wanted this frame.
 *
 * The album card: whether it shows, what it is for (PH_CARD_*), the photo
 * it adds, the album it renames, the name typed in it and whether its field
 * is still to take the keyboard.  The album whose deletion is asked about
 * (empty for none), which the window confirms.  Albums are kept by their
 * ids, since their indices change with their names.  Where the lists were
 * last drawn, for a right click on an album.
 *
 * For the window: the marks or the albums changed (to save), the library
 * to read again, an import asked for (PH_ACTION_IMPORT or
 * PH_ACTION_IMPORT_FOLDER or _PICTURES; 0 for none), the generation of the library (a
 * result of another is not taken).  The
 * notice at the bottom until a time, whether the window stands on glass,
 * and whether the program is to end.
 */
struct ph_view {
	int list;
	size_t album;
	struct kl_scroll lists_scroll;
	struct kl_scroll grid_scroll;
	long chosen;
	int columns;
	int reveal;

	unsigned char *picked;
	size_t picked_count;
	size_t picked_logged;
	long anchor;
	int picking;

	/* The modifiers held (main.c tracks them), and the ones at the last press of a button. */
	unsigned modifiers;
	unsigned press_modifiers;

	/* A finger's long press the next frame's grid takes (the photo under it). */
	int long_pressed;
	double long_x;
	double long_y;

	/*
	 * The zoom of the photo shown whole (zoom.c): how many times the
	 * fitted size (1 for fitted), and the place of the picture at the
	 * middle of its area, as shares of the picture (0.5, 0.5 for its
	 * middle).  The fitted size and the area of the last frame (logical
	 * units), and what of the zoom was said last.
	 */
	double zoom;
	double middle_x;
	double middle_y;
	double fit_width;
	double fit_height;
	double area_x;
	double area_y;
	double area_width;
	double area_height;
	double logged_zoom;
	double logged_x;
	double logged_y;

	/*
	 * How far a finger has pulled the zoomed picture past an edge (logical
	 * units, the way the picture moves; pan.c), 0 otherwise.  Whether the
	 * touch now down stopped a glide (its tap counts for no double tap),
	 * and whether the last click of the picture was such a tap.
	 */
	double pull_x;
	double pull_y;
	int tap_caught;
	int tap_spent;

	/* The main button is held (main.c), and a press on a zoomed picture drags it, from this place. */
	int button_held;
	int panning;
	double pan_x;
	double pan_y;

	long open;
	struct kl_image picture;
	int picture_turns;
	int picture_failed;
	int slideshow;
	uint64_t slide_at;

	struct ph_thumb *thumbs;
	size_t thumb_count;
	size_t kept;
	uint64_t frame;
	size_t wants[PH_WANTS_MAX];
	size_t want_count;

	int adding;
	int card_kind;
	long card_photo;
	char card_album[PH_ID_SIZE];
	int card_focus;
	struct kl_field album_name;
	char delete_album[PH_ID_SIZE];
	struct kl_rect lists_area;

	/*
	 * The identities a deletion was asked for (allocated; removing_count of
	 * them, 0 for none), taken before a reread changes the photos' indices.
	 * main.c takes them over.
	 */
	char (*removing)[PH_ID_SIZE];
	size_t removing_count;
	int save;
	int refresh;
	unsigned import;
	unsigned generation;
	char notice[PH_MESSAGE_MAX];
	uint64_t notice_until;
	int glass;
	int quit;

	/*
	 * A drag of a photo out of the window: a press held on a
	 * cell or on the photo shown whole arms it (the photo, where the
	 * pointer was, and the frame that saw the press held); far enough
	 * away it becomes the compositor's drag (main.c).
	 */
	int drag_armed;
	long drag_photo;
	double drag_press_x;
	double drag_press_y;
	uint64_t drag_frame;

	/* Resizable lists sidebar width state and divider interaction. */
	struct pn_panes panes;

	/*
	 * Previous grid layout and scroll anchor used to keep the first visible
	 * photo in place when the grid width changes without user scrolling.
	 */
	int grid_valid;
	int grid_list;
	size_t grid_album;
	unsigned grid_generation;
	size_t grid_count;
	int grid_width;
	int grid_columns;
	int grid_cell;
	int anchor_valid;
	size_t anchor_place;
	double anchor_fraction;
	double anchor_above;
	double anchor_y;
};

/*
 * What a reread of the library keeps of the view, by ids (the photos'
 * indices change with the library): the list and its album, the photos
 * shown whole, chosen, on the album card and armed for a drag (empty for
 * none), whether the card that makes or renames an album showed, the photos
 * selected (allocated; ph_view_restore frees them), the picture shown whole
 * with the turns it was made with and whether it failed, the slideshow and
 * when it goes on, and the grid's place.
 */
struct ph_view_keep {
	int list;
	char album[PH_ID_SIZE];
	char open[PH_ID_SIZE];
	char chosen[PH_ID_SIZE];
	char card[PH_ID_SIZE];
	int naming;
	char drag[PH_ID_SIZE];
	char (*picked)[PH_ID_SIZE];
	size_t picked_count;
	int picking;
	struct kl_image picture;
	int picture_turns;
	int picture_failed;
	int slideshow;
	uint64_t slide_at;
	double grid_y;
};

/*
 * A picture the thread made: the photo, whether it is the whole picture
 * (else a thumbnail), the turns it was made with, the library's
 * generation, the error (0, or why it could not be made) and the picture.
 */
struct ph_result {
	size_t photo;
	int whole;
	int turns;
	unsigned generation;
	int error;
	struct kl_image image;
};

/* The pictures of the files, made by keiland-preview in its sandbox (photos/decode.c). */
struct preview_picture;
int ph_preview(const char *path, int side, int cover, struct kl_image *image);
void ph_preview_adopt(struct preview_picture *picture, struct kl_image *image);
int ph_turn(const struct kl_image *picture, int turns, struct kl_image *turned);

/* The thread that makes them, the thumbnails kept in a cache folder (thumbs.c). */
int ph_worker_start(const char *cache);
void ph_worker_stop(void);
int ph_worker_queue(size_t photo, int whole, int turns, const char *path, const char *id, unsigned generation);
void ph_worker_drop_thumbs(void);
int ph_worker_take(struct ph_result *result);
int ph_worker_busy(void);

/* The photos selected (pick.c); the list shown is given as indices into the library's photos. */
void ph_pick_only(struct ph_view *view, long photo);
void ph_pick_toggle(struct ph_view *view, long photo);
void ph_pick_range(struct ph_view *view, const size_t *indices, size_t count, long photo);
void ph_pick_all(struct ph_view *view, const size_t *indices, size_t count);
void ph_pick_none(struct ph_view *view);

/* The zoom of the photo shown whole (zoom.c); places are logical units of the window. */
void ph_view_zoom(struct ph_view *view, double factor, double x, double y);
void ph_view_pan(struct ph_view *view, double dx, double dy);
void ph_view_fit(struct ph_view *view);
void ph_view_place(struct ph_view *view, double *left, double *top, double *width, double *height);

/* The view (view.c). */
int ph_view_init(struct ph_view *view);
void ph_view_release(struct ph_view *view);
int ph_view_reset(struct ph_view *view);
void ph_view_remember(struct ph_view *view, struct ph_view_keep *keep);
void ph_view_restore(struct ph_view *view, struct ph_view_keep *keep);
void ph_view_action(struct ph_view *view, unsigned action, uint64_t now_us);
void ph_view_modifiers(struct ph_view *view, unsigned modifiers);
void ph_view_long_press(struct ph_view *view, double x, double y);
size_t ph_view_picked(const struct ph_view *view, size_t *indices, size_t capacity);
void ph_view_key(struct ph_view *view, uint32_t key, unsigned modifiers, uint64_t now_us);
void ph_view_result(struct ph_view *view, struct ph_result *result);
void ph_view_open(struct ph_view *view, long photo, uint64_t now_us);
int ph_view_wait(const struct ph_view *view, uint64_t now_us);
int ph_view_tick(struct ph_view *view, uint64_t now_us);
void ph_view_draw(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);
size_t ph_view_panels(const struct ph_view *view, int width, int height, struct kl_glass_panel *panels, size_t capacity);
void ph_view_notice(struct ph_view *view, const char *message, uint64_t now_us);
long ph_view_drag_check(struct ph_view *view, double x, double y);
int ph_view_album_context(struct ph_view *view, double x, double y, uint64_t now_us);
void ph_view_album_delete_answer(struct ph_view *view, int confirmed, uint64_t now_us);

#endif

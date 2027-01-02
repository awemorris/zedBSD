/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The glass look's drawing, shared by glass.c (images, glyphs, shapes) and
 * shell.c (windows, title bars, the system bar).
 */

#ifndef KWL_GLASS_H
#define KWL_GLASS_H

#include "compose.h"
#include "icons.h"

/* A part of a line of text (line-order.h). */
struct kwl_line_span;

/* The atlas's index of the multiplication sign (the close button). */
#define GLASS_CLOSE_GLYPH	95U

/*
 * The atlas's indices of the check mark and the single right angle quote
 * (the System Menu's checked items and submenu arrows).  A check the font
 * lacks is taken from another font; the quote is left empty then, and
 * glass_glyph_advance reports 0.
 */
#define GLASS_CHECK_GLYPH	96U
#define GLASS_ARROW_GLYPH	97U

/* The shapes the panel shader draws (shaders/panel.frag). */
#define MODE_GLASS		0.0f
#define MODE_SHADOW		1.0f
#define MODE_IMAGE		2.0f
#define MODE_SOLID		3.0f
#define MODE_RING		4.0f
#define MODE_TEXT		5.0f
#define MODE_BLUR		6.0f

/*
 * The saturation (the greatest channel less the least) from which a colour
 * keeps its hue in the dark appearance (glass.c, ws089-p017); below it the
 * colour's lightness is turned over.
 */
#define GLASS_DARK_SATURATION	0.25f

/*
 * The least brightness of words in the dark appearance (4.5 to 1 on a dark
 * grey of a fifth, the brightest the dark glass is drawn), and the most steps
 * to it.
 */
#define GLASS_DARK_TEXT_LEAST	0.38f
#define GLASS_DARK_TEXT_STEPS	10U

/*
 * The grey (0x383e4a) of what stands out from the dark appearance's ground:
 * the on-screen keyboard's acting keys and a corner's disc off its diagonal.
 * The light appearance's pale grey turned over would be the ground's black.
 */
#define GLASS_RAISED_RED	0.220f
#define GLASS_RAISED_GREEN	0.243f
#define GLASS_RAISED_BLUE	0.290f
#define GLASS_RAISED_ALPHA	0.95f

/* The corner radius of title bars and bodies. */
#define GLASS_RADIUS		14.0f

/*
 * What an application's cut-out picture shows (glass_draw_app_tile,
 * BUG-237): what was drawn under the tile (a dark ground, where the hole
 * reads as a hole), or the blurred scene the light glass under the tile
 * frosts (a near-white ground, where the plain hole would read as a white
 * picture).
 */
enum glass_hole {
	GLASS_HOLE_GROUND,
	GLASS_HOLE_SCENE,
	GLASS_HOLE_WALLPAPER
};

/*
 * The text sizes: the system bar, the titles, the close sign, App Home's
 * icon letters, its search text, and its clock's time (ws181-p006: the
 * digits and the colon only).
 */
enum glass_size {
	SIZE_BAR,
	SIZE_TITLE,
	SIZE_SIGN,
	SIZE_ICON,
	SIZE_SEARCH,
	SIZE_CLOCK
};

/*
 * The mark's colours: the translucent glass of the boot splash (the
 * greeter and the lock screen), or the deeper and less see-through ones
 * that read on the light system bar (the launcher, ws035-p118).
 */
enum glass_mark_look {
	GLASS_MARK_SPLASH,
	GLASS_MARK_BAR
};

/*
 * One shape for the panel shader, in output pixels: the quad drawn, the
 * rounded box the shader measures from (it may reach past the quad), the
 * part of the image, a color, and how the shape is drawn.  opacity fades the
 * whole shape.  A shape with no image of its own gives the shader the
 * blurred wallpaper.
 */
struct glass_shape {
	float quad[4];
	float box[4];
	float uv[4];
	float color[4];
	float radius;
	float mode;
	float soft;
	float opaque;
	float edge;
	float opacity;
	VkDescriptorSet set;
	/* Nonzero for a shape drawn in its light colours in the dark appearance too (a window of a client that does not know the appearance, panels.c). */
	unsigned light;
	/* Nonzero for glass drawn as the dark appearance's dark glass in either appearance (the system bar, ws099-p034). */
	unsigned dark_glass;
	/* Nonzero for glass that washes the whole screen, on which cards stand: the dark appearance turns its colour over, and does not make it the bar's black (the login and lock screens). */
	unsigned wash;
};

void glass_shape_init(struct glass_shape *shape, float x, float y, float width, float height);
void glass_shape_draw(struct kwl_server *server, struct kwl_list *command, const struct glass_shape *shape);
void glass_shape_draw_except(struct kwl_server *server, struct kwl_list *command, const struct glass_shape *shape, const float (*holes)[4], unsigned hole_count);
int glass_shape_crop(const struct glass_shape *shape, const float *rect, struct glass_shape *piece);
void glass_opaque_inside(const float *box, float radius, float *hole);
void glass_draw_solid(struct kwl_server *server, struct kwl_list *command, float x, float y, float width, float height, float radius, const float *color);
/* The battery of the bar and of the status popup: 25 wide, 38 with the "+" while plugged in (shell.c). */
void glass_draw_battery(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t middle, int percent, unsigned plugged, const float *ink);
int32_t glass_text_width(struct kwl_server *server, enum glass_size size, const char *text);
/*
 * Where a caret and a selection (byte offsets) fall in a line with
 * right-to-left text as glass_draw_text draws it: -1 and no part for a line
 * without such text, whose places are the widths of its beginnings.
 */
int32_t glass_text_caret(struct kwl_server *server, enum glass_size size, const char *text, size_t offset);
unsigned glass_text_spans(struct kwl_server *server, enum glass_size size, const char *text, size_t from, size_t to, struct kwl_line_span *spans);
void glass_draw_text(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t x, int32_t baseline, const char *text, int32_t limit, const float *color);
void glass_draw_text_middle(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t x, int32_t baseline, const char *text, int32_t limit, const float *color);
void glass_draw_text_centred(struct kwl_server *server, struct kwl_list *command, enum glass_size size, int32_t centre, int32_t baseline, const char *text, int32_t limit, const float *color);
void glass_draw_glyph(struct kwl_server *server, struct kwl_list *command, enum glass_size size, unsigned index, int32_t x, int32_t baseline, const float *color);
int32_t glass_glyph_advance(struct kwl_server *server, enum glass_size size, unsigned index);
int glass_large_prepare(struct kwl_server *server, unsigned pixels);
int32_t glass_large_text_width(struct kwl_server *server, const char *text);
void glass_draw_large_text(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t baseline, const char *text, const float *color);
void glass_draw_icon(struct kwl_server *server, struct kwl_list *command, unsigned icon, int32_t x, int32_t y, unsigned pixels, const float *color);
void glass_draw_app_tile(struct kwl_server *server, struct kwl_list *command, unsigned icon, float x, float y, float pixels, float opacity, float lighten, enum glass_hole hole);
void glass_draw_app_tile_reflection(struct kwl_server *server, struct kwl_list *command, unsigned icon, float x, float y, float pixels, float height, float opacity);
void glass_draw_mark(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t y, unsigned pixels, enum glass_mark_look look, float opacity);

/*
 * Makes the plain look's text resources: the glyph atlas (and its glyph
 * worker) and the applications' tiles, without the wallpaper, its blurred
 * copy or the blur thread.  compose->glass is made (or, after a glass
 * look that failed to open part way, kept) and marked lite.
 * Input: server with compose open and the host image batch begun (called
 *   from kwl_compose_open before kwl_host_image_batch_end).
 * Output: 0 when the plain look has at least one descriptor set to draw its
 *   shapes with (the atlas's, else the tiles'); glass->text says whether
 *   text can be drawn.  ENOMEM when the record cannot be allocated; EIO
 *   when neither the atlas nor the tiles could be made (compose->glass is
 *   left for kwl_glass_close in every case).
 * Precondition: server->glass == 0.
 */
int kwl_glass_open_text(struct kwl_server *server);

/* Tells whether the look's record is the plain look's text only (1) or a glass look's (0); 0 without a record. */
int kwl_glass_lite(const struct kwl_server *server);

/* Tells whether the glass look is drawn solid (no blur, no wallpaper, no see-through panels): 1, else 0. */
int kwl_glass_solid(const struct kwl_server *server);

VkDescriptorSet glass_wallpaper_set(struct kwl_server *server);
const struct kwl_import *glass_blurred(struct kwl_server *server);
void glass_draw_halves(struct kwl_server *server, struct kwl_list *command, VkDescriptorSet left, VkDescriptorSet right);
void glass_draw_crossfade(struct kwl_server *server, struct kwl_list *command, VkDescriptorSet set, float mix);

/*
 * The system bar's colours in the appearance shown (ws099-p034b, the
 * 2026-10-06 user decision): in the dark appearance light ink on the dark
 * glass of p034, in the light appearance the floating title bar's dark ink
 * on its white glass.  The ink, a faint line, a group pill's fill and edge,
 * a lit place, a faint place, and whether the bar is light.
 */
struct glass_bar_colours {
	float ink[4];
	float line[4];
	float fill[4];
	float edge[4];
	float lit[4];
	float faint[4];
	unsigned light;
};

void kwl_glass_bar_colours(struct kwl_server *server, struct glass_bar_colours *colours);

/* The applications' icons in the system bar and their previews (apps-bar.c), drawn with the shell's marks and Wiseview's tiles (shell.c). */
int kwl_apps_bar_draw(struct kwl_server *server, struct kwl_list *command, unsigned slot);
void kwl_apps_bar_draw_popup(struct kwl_server *server, struct kwl_list *command);
int kwl_apps_bar_popup_box(struct kwl_server *server, struct kwl_overlay_box *box);
void kwl_glass_draw_app_mark(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, int32_t x, int32_t middle, int32_t size, float alpha);
void kwl_switch_draw(struct kwl_server *server, struct kwl_list *command);

/* The power dialog over everything but the cursor (power-dialog.c, ws099-p037). */
void kwl_power_dialog_draw(struct kwl_server *server, struct kwl_list *command);
void kwl_glass_draw_preview(struct kwl_server *server, struct kwl_list *command, struct kwl_object *surface, int32_t x, int32_t y, int32_t width, int32_t height, int over);

/* The login screen in place of the desktop (greeter.c). */
void kwl_greeter_draw(struct kwl_server *server, struct kwl_list *command);

/* The network's icon in the system bar and its menu (network.c). */
void kwl_network_draw_icon(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t top, const float *ink);
void kwl_network_draw_menu(struct kwl_server *server, struct kwl_list *command);
void kwl_arrange_draw(struct kwl_server *server, struct kwl_list *command);
int kwl_arrange_showing(struct kwl_server *server);
int kwl_arrange_box(struct kwl_server *server, struct kwl_overlay_box *box);
void kwl_volume_draw_icon(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t top, const float *ink);
void kwl_volume_draw_popup(struct kwl_server *server, struct kwl_list *command);
void kwl_status_panel_draw(struct kwl_server *server, struct kwl_list *command);

/* Bluetooth's icon in the system bar and its menu, and the pairing's window over everything (bluetooth-bar.c, bluetooth-ask.c, ws143-p006). */
void kwl_bluetooth_draw_icon(struct kwl_server *server, struct kwl_list *command, int32_t x, int32_t top, const float *ink);
void kwl_bluetooth_draw_menu(struct kwl_server *server, struct kwl_list *command);
void kwl_power_menu_draw(struct kwl_server *server, struct kwl_list *command);
void kwl_bluetooth_ask_draw(struct kwl_server *server, struct kwl_list *command);

/* The second level of Cloud Storage under its icon (cloud-bar.c). */
void kwl_cloud_draw_menu(struct kwl_server *server, struct kwl_list *command);

/* App Home under the desktop layer (home.c). */
void kwl_home_draw(struct kwl_server *server, struct kwl_list *command, float progress);
void kwl_glass_draw_desktop_picture(struct kwl_server *server, struct kwl_list *command, struct kwl_object **windows, unsigned count);
void kwl_glass_draw_anim_picture(struct kwl_server *server, struct kwl_list *command);
int kwl_glass_anim_picturable(struct kwl_server *server, struct kwl_object **windows, unsigned count);
int kwl_home_launch_tile(struct kwl_server *server, float *x, float *y, float *size, float *radius);
void kwl_home_draw_clock_over(struct kwl_server *server, struct kwl_list *command, float progress);
void kwl_home_clock_damage(struct kwl_server *server);
void kwl_home_draw_stage(struct kwl_server *server, struct kwl_list *command, const float (*under)[4], unsigned under_count);
void kwl_home_stage_prewarm(struct kwl_server *server);
void kwl_glass_prewarm(struct kwl_server *server);
void kwl_home_draw_content(struct kwl_server *server, struct kwl_list *command, float progress, unsigned neutral);
uint64_t kwl_home_picture_key(struct kwl_server *server);
uint32_t glass_wallpaper_version(struct kwl_server *server);
uint32_t glass_tiles_ready(struct kwl_server *server);
void glass_glyph_guard_begin(struct kwl_server *server);
uint32_t glass_glyph_guard_end(struct kwl_server *server);
void kwl_home_draw_head(struct kwl_server *server, struct kwl_list *command);
void kwl_corner_draw(struct kwl_server *server, struct kwl_list *command);

/* The notifications' popup over the windows and the bar (notify-popup.c, ws156-p003). */
void kwl_notify_popup_draw(struct kwl_server *server, struct kwl_list *command);

/* The on-screen keyboard over everything (keyboard.c). */
void kwl_keyboard_draw(struct kwl_server *server, struct kwl_list *command);

#endif

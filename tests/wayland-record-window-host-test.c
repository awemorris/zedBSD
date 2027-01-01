/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of one window's recording picture (record-window.c): the
 * quads are recorded by compose.c into its display list, the list replayed on
 * the host's software Vulkan, and the pixels read back.  The windows are the
 * plain look's, drawn by popup.c and subsurface.c as the compositor draws
 * them.
 *
 *   picture   the lower of two overlapping windows alone: its sub-surface,
 *             its popups and its sheet, neither the window over it nor that
 *             window's popup, a see-through corner on the appearance's ground
 *   cursor    drawn while the pointer is over the window, not while another
 *             window is over that point
 *   secret    no cursor while a dialog, the on-screen keyboard or a screen of
 *             the compositor is at the pointer (the compositor's own rule of
 *             a secret's place, input-secret.c)
 *   drag      the window's own client's drag with its icon; another client's
 *             drag only as the arrow
 *   mark      the picture's mark (kwl_record_window_mark): the same while a
 *             dialog is typed into or another window changes, another for a
 *             commit of the window's parts and the pointer's moves over it,
 *             minimized or on another desktop too
 *   nested    a sheet hung under the window's sheet is the window's too
 *   opacity   the windows' opacity setting does not thin the picture's parts
 *   large     a window over the GPU's largest image is refused
 *   hidden    half off the desktop and minimized, drawn whole
 *   scale     at 125 % an even picture of the window's size
 *   size      a window of another size ends the recording; one too small
 *             is refused
 *   head      a second display's own pass (heads.c) draws the recording's
 *             panel there, and is drawn again while the panel is on it
 *   screen    the frame's own pass gives the same bytes with the window's
 *             pass before it as without
 *   gone      the window destroyed while two frames that draw it are in
 *             flight: the recording ends, nothing of the window is touched
 */

#include "userland/desktop/wayland/compose.c"

#include "userland/desktop/wayland/popup.h"
#include "userland/desktop/wayland/record.h"
#include "userland/desktop/wayland/record-window.h"

#include <stdlib.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* The desktop drawn into, in units. */
#define TARGET_WIDTH	320U
#define TARGET_HEIGHT	240U

/* Stops the run when a Vulkan call fails: nothing after it can be checked. */
#define MUST(call) must((call), #call, __LINE__)

/* A surface of the test: its object, its buffer and its image. */
struct window {
	struct kwl_object surface;
	struct kwl_object buffer;
	struct kwl_import image;
	uint32_t width;
	uint32_t height;
	struct kwl_object role;
	struct kwl_object top;
};

/* A pixel's colour, as the bytes B, G, R. */
struct colour {
	uint8_t blue;
	uint8_t green;
	uint8_t red;
};

static const struct colour red = { 40U, 40U, 200U };
static const struct colour blue = { 200U, 60U, 30U };
static const struct colour green = { 30U, 180U, 40U };
static const struct colour yellow = { 20U, 220U, 220U };
static const struct colour magenta = { 180U, 30U, 180U };
static const struct colour cyan = { 220U, 220U, 20U };
static const struct colour white = { 255U, 255U, 255U };
static const struct colour light = { 245U, 243U, 242U };
static const struct colour dark = { 34U, 31U, 30U };

/* The compositor's state the quads are drawn with. */
static struct kwl_server server;
static struct kwl_compose compose;
static struct kwl_client client;

/* The frame's target: its pass, image, framebuffer and read-back buffer. */
static VkRenderPass target_pass;
static VkImage target;
static VkImageView target_view;
static VkFramebuffer framebuffer;
static VkBuffer readback;
static VkDeviceMemory readback_memory;
static uint8_t *pixels;

/* The command buffers: one to work with, two left in flight. */
static VkCommandBuffer command;
static VkCommandBuffer flying[2];

/* The surfaces: the window recorded, the one over it, and their parts. */
static struct window lower;
static struct window upper;
static struct window child;
static struct window menu;
static struct window edge;
static struct window sheet;
static struct window other_menu;
static struct window nested;
static struct kwl_import arrow;

/* The opacity of the windows as the drawing read it. */
static float opacity_drawn;

/* What the compositor shows over the desktop, played. */
static int dialog_shows;
static int keyboard_shows;
static int menu_shows;
static int power_shows;

/* Another client, its drag's origin and its drag's icon. */
static struct kwl_client other_client;
static struct window drag_icon;
static struct kwl_object other_origin;

/* The recording's panel, played: whether it is on the other displays, and the passes that drew it. */
static int panel_spreads;
static unsigned panel_draws;
static unsigned panel_output;

/* The stops record-window.c asked, and the checks. */
static unsigned stops;
static enum kwl_record_end stop_end;
static unsigned failures;
static unsigned checks;

static void must(VkResult result, const char *what, int line);
static void check(int condition, const char *name);
static void setup(void);
static void setup_target(void);
static uint32_t memory_for(uint32_t bits, VkMemoryPropertyFlags wanted);
static void make_image(struct kwl_import *image);
static void make_window(struct window *window, uint32_t width, uint32_t height, struct colour colour, uint32_t kind);
static void fill_image(struct kwl_import *image, uint32_t width, uint32_t height, struct colour colour, unsigned clear_corner);
static void link_object(struct kwl_object *object);
static void scene(void);
static int draw_picture(VkExtent2D extent, int wait);
static void copy_and_wait(VkImage image, VkExtent2D extent);
static void expect_at(const char *what, VkExtent2D extent, int32_t x, int32_t y, struct colour colour);
static void draw_screen(int with_window, uint8_t *out);
static void case_picture(void);
static void case_cursor(void);
static void case_secret(void);
static void case_drag(void);
static void case_mark(void);
static void case_head(void);
static void case_nested(void);
static void expect_mark(const char *what, int changed);
static void expect_cursor(const char *what, int drawn);
static void case_hidden(void);
static void case_scale(void);
static void case_screen(void);
static void case_size(void);
static void case_gone(void);

/* Runs every case and reports the count. */
int
main(
	void)
{
	setup();
	scene();
	case_picture();
	case_cursor();
	case_secret();
	case_drag();
	case_mark();
	case_head();
	case_nested();
	case_hidden();
	case_scale();
	case_screen();
	case_size();
	case_gone();

	printf("wayland-record-window-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* The lower window alone, with what is its own. */
static void
case_picture(
	void)
{
	VkExtent2D extent;
	struct kwl_object *found;
	struct kwl_object *surfaces[8];
	unsigned count;
	int error;

	error = kwl_record_window_ready(&server, &lower.surface, &extent);
	check(error == 0 && extent.width == 160U && extent.height == 140U, "the picture is the window's size");
	kwl_record_window_keep(&lower.surface);
	error = kwl_record_window_open(&server, &lower.surface);
	check(error == 0, "the picture is made");
	check(draw_picture(extent, 1), "drawn");
	expect_at("the window", extent, 5, 5, red);
	expect_at("its sub-surface", extent, 15, 15, green);
	expect_at("its popup", extent, 105, 35, yellow);
	expect_at("a popup reaching out, cut at the window", extent, 156, 75, yellow);
	expect_at("its sheet", extent, 65, 95, magenta);
	expect_at("not the window over it", extent, 45, 45, red);
	expect_at("not the popup of the window over it", extent, 48, 48, red);
	expect_at("a see-through corner on the light ground", extent, 150, 130, light);
	server.dark = 1U;
	check(draw_picture(extent, 1), "drawn in the dark appearance");
	expect_at("on the dark ground", extent, 150, 130, dark);
	server.dark = 0U;

	/* Whose surfaces and whose points. */
	check(kwl_record_window_owns(&child.surface) && kwl_record_window_owns(&menu.surface) &&
	    kwl_record_window_owns(&sheet.surface) && kwl_record_window_owns(&lower.surface), "its parts are its own");
	check(!kwl_record_window_owns(&upper.surface) && !kwl_record_window_owns(&other_menu.surface), "another's are not");
	found = kwl_record_window_at(&server, 30, 150);
	check(found == &lower.surface, "a point of the window");
	found = kwl_record_window_at(&server, 100, 100);
	check(found == &upper.surface, "a point under the window over it");
	found = kwl_record_window_at(&server, 125, 55);
	check(found == &lower.surface, "a point of its popup");
	found = kwl_record_window_at(&server, 85, 115);
	check(found == &upper.surface, "the window over its sheet");
	found = kwl_record_window_at(&server, 300, 10);
	check(found == NULL, "no window");

	/* Its popups are added to the frame's list once. */
	surfaces[0] = &menu.surface;
	count = kwl_record_window_collect(&server, surfaces, 1U, 8U);
	check(count == 2U && surfaces[1] == &edge.surface, "its other popup added, not the other window's");
}

/* The cursor only while the pointer is over the window. */
static void
case_cursor(
	void)
{
	VkExtent2D extent = { 160U, 140U };

	server.arrow = &arrow;
	server.pointer_x = 23;
	server.pointer_y = 150;
	check(draw_picture(extent, 1), "drawn");
	expect_at("the cursor over the window", extent, 4, 131, white);
	server.pointer_x = 100;
	server.pointer_y = 100;
	check(draw_picture(extent, 1), "drawn");
	expect_at("no cursor of a point under another window", extent, 81, 81, red);
	server.arrow = NULL;
}

/* No cursor while something of the compositor's is at the pointer: its place would tell what is typed there. */
static void
case_secret(
	void)
{
	server.arrow = &arrow;
	server.pointer_x = 23;
	server.pointer_y = 150;
	expect_cursor("the cursor with nothing over it", 1);
	dialog_shows = 1;
	expect_cursor("no cursor while a dialog shows", 0);
	dialog_shows = 0;
	keyboard_shows = 1;
	expect_cursor("no cursor on the on-screen keyboard", 0);
	keyboard_shows = 0;
	server.pointer_secret = 1U;
	expect_cursor("no cursor of a place set while a secret was typed", 0);
	server.pointer_secret = 0U;
	menu_shows = 1;
	expect_cursor("no cursor while a menu is open", 0);
	menu_shows = 0;
	power_shows = 1;
	expect_cursor("no cursor while the power dialog shows", 0);
	power_shows = 0;
	server.home_to = 1.0f;
	expect_cursor("no cursor over App Home", 0);
	server.home_to = 0.0f;
	server.wiseview = 1.0f;
	expect_cursor("no cursor over Wiseview", 0);
	server.wiseview = 0.0f;
	expect_cursor("the cursor again", 1);
	server.arrow = NULL;
}

/* A drag's icon goes into the picture only when the window's own client drags. */
static void
case_drag(
	void)
{
	VkExtent2D extent = { 160U, 140U };

	server.arrow = &arrow;
	server.pointer_x = 23;
	server.pointer_y = 120;
	server.dnd_active = 1U;
	server.dnd_icon = &drag_icon.surface;

	/* The window's own client's drag: its icon and the arrow. */
	drag_icon.surface.client = &client;
	other_origin.client = &client;
	server.dnd_origin = &other_origin;
	check(draw_picture(extent, 1), "drawn");
	expect_at("its own drag's icon", extent, 25, 115, cyan);

	/* Another client's: the arrow alone. */
	drag_icon.surface.client = &other_client;
	other_origin.client = &other_client;
	check(draw_picture(extent, 1), "drawn");
	expect_at("not another's drag's icon", extent, 25, 115, red);
	expect_at("the arrow of another's drag", extent, 4, 101, white);

	/* Another's drag over something secret: nothing. */
	dialog_shows = 1;
	check(draw_picture(extent, 1), "drawn");
	expect_at("no arrow of a drag over a dialog", extent, 4, 101, red);
	dialog_shows = 0;

	server.dnd_active = 0U;
	server.dnd_icon = NULL;
	server.dnd_origin = NULL;
	server.arrow = NULL;
}

/*
 * The picture's mark changes only when the picture would: a frame drawn for a
 * dialog's typing or another window must not make the recording take one.
 */
static void
case_mark(
	void)
{
	server.arrow = &arrow;
	server.pointer_x = 23;
	server.pointer_y = 150;
	expect_mark("the first look", 1);
	expect_mark("nothing happened", 0);

	/* A commit of each of the window's parts, not of another's. */
	lower.surface.adoptions++;
	expect_mark("the window's commit", 1);
	child.surface.adoptions++;
	expect_mark("its sub-surface's commit", 1);
	menu.surface.adoptions++;
	expect_mark("its popup's commit", 1);
	sheet.surface.adoptions++;
	expect_mark("its sheet's commit", 1);
	upper.surface.adoptions++;
	other_menu.surface.adoptions++;
	expect_mark("another window's commits", 0);

	/* Places: a sub-surface's counts, the window's own on the desktop does not. */
	child.surface.sub_x = 11;
	expect_mark("its sub-surface moved", 1);
	child.surface.sub_x = 10;
	expect_mark("and back", 1);
	server.pointer_x = 300;
	server.pointer_y = 10;
	expect_mark("the pointer left", 1);
	server.pointer_x = 301;
	expect_mark("its moves elsewhere", 0);
	lower.surface.x += 1;
	sheet.surface.x += 1;
	expect_mark("the window moved as a whole", 0);
	lower.surface.x -= 1;
	sheet.surface.x -= 1;

	/* The pointer over the window. */
	server.pointer_x = 23;
	server.pointer_y = 150;
	expect_mark("the pointer back", 1);
	server.pointer_x = 24;
	expect_mark("its move over the window", 1);

	/* While a dialog is typed into, the on-screen keyboard is pressed or a menu chosen from: the cursor goes, and nothing after. */
	dialog_shows = 1;
	expect_mark("a dialog opens over it", 1);
	server.pointer_x = 30;
	server.pointer_y = 151;
	expect_mark("the pointer on the dialog", 0);
	upper.surface.adoptions++;
	expect_mark("a frame of the dialog's typing", 0);
	dialog_shows = 0;
	keyboard_shows = 1;
	expect_mark("still no cursor, on the keyboard", 0);
	server.pointer_x = 26;
	expect_mark("its keys pressed with the pointer", 0);
	keyboard_shows = 0;
	menu_shows = 1;
	expect_mark("a menu open", 0);
	server.pointer_x = 31;
	expect_mark("the pointer on the menu", 0);
	menu_shows = 0;
	expect_mark("the cursor again", 1);

	/* Another client's drag shows the arrow alone: its icon changes nothing. */
	other_origin.client = &other_client;
	drag_icon.surface.client = &other_client;
	server.dnd_active = 1U;
	server.dnd_origin = &other_origin;
	server.dnd_icon = &drag_icon.surface;
	expect_mark("another's drag begins", 1);
	drag_icon.surface.adoptions++;
	expect_mark("another's icon changes", 0);
	other_origin.client = &client;
	drag_icon.surface.client = &client;
	expect_mark("its own drag", 1);
	drag_icon.surface.adoptions++;
	expect_mark("its own icon changes", 1);
	server.dnd_active = 0U;
	server.dnd_origin = NULL;
	server.dnd_icon = NULL;
	expect_mark("the drag ends", 1);

	/* Minimized and on another desktop, its commits still count. */
	server.pointer_x = 300;
	server.pointer_y = 10;
	lower.surface.minimized = 1U;
	expect_mark("minimized", 1);
	lower.surface.adoptions++;
	expect_mark("a commit while minimized", 1);
	lower.surface.minimized = 0U;
	lower.surface.desktop = 1U;
	lower.surface.adoptions++;
	expect_mark("a commit on another desktop", 1);
	lower.surface.desktop = 0U;
	server.arrow = NULL;
}

/*
 * The pass of a second display (the extended desktop) draws the panel, which
 * holds the chosen window's frame and count there, and is remembered so that
 * the display is drawn again when the panel leaves it.
 */
static void
case_head(
	void)
{
	static struct kwl_list list;
	struct kwl_head *head;

	head = &compose.heads[0];
	compose.display_mode = KWL_DISPLAYS_EXTENDED;
	head->in_frame = 1U;
	head->open = 1U;
	head->x = TARGET_WIDTH;
	head->width = TARGET_WIDTH;
	head->height = TARGET_HEIGHT;
	head->output.width = TARGET_WIDTH;
	head->output.height = TARGET_HEIGHT;

	/* The pointer far from that display, which would draw it for the cursor. */
	server.pointer_x = 0;
	server.pointer_y = 0;

	panel_spreads = 1;
	panel_draws = 0U;
	kwl_list_reset(&list);
	kwl_heads_record(&server, &list, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	check(panel_draws == 1U && panel_output == 1U, "the panel drawn on the second display");
	check(head->showed != 0U, "that display is drawn again");

	panel_spreads = 0;
	kwl_list_reset(&list);
	kwl_heads_record(&server, &list, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	check(head->showed == 0U, "then left as it is");
	head->in_frame = 0U;
	head->open = 0U;
	kwl_compose_bind_forget(&compose);
}

/* The recording's panel (record-panel.c), played. */
void
kwl_record_panel_draw(
	struct kwl_server *desktop,
	struct kwl_list *command)
{
	(void)command;
	panel_draws++;
	panel_output = desktop->view_output;
}

int
kwl_record_panel_spreads(void)
{
	return panel_spreads;
}

/*
 * A sheet over the window's sheet belongs to the window: drawn, its own for
 * what holds the picture and for a press; and the parts are drawn as opaque
 * as they are whatever the windows' opacity is set to.
 */
static void
case_nested(
	void)
{
	VkExtent2D extent = { 160U, 140U };
	struct kwl_object *found;
	struct kwl_object **link;

	/* A second sheet, hung under the first, over a part of the window. */
	make_window(&nested, 20U, 20U, cyan, KWL_TOPLEVEL);
	nested.surface.parent_window = &sheet.surface;
	nested.surface.x = 140;
	nested.surface.y = 30;
	nested.surface.map_order = 4U;

	server.window_opacity = 0.5f;
	opacity_drawn = 0.0f;
	check(draw_picture(extent, 1), "drawn");
	expect_at("a sheet of the sheet", extent, 125, 15, cyan);
	check(opacity_drawn == 1.0f, "the parts drawn at full opacity");
	check(server.window_opacity == 0.5f, "the setting given back");
	server.window_opacity = 1.0f;
	check(kwl_record_window_owns(&nested.surface), "the nested sheet is its own");
	found = kwl_record_window_at(&server, 145, 35);
	check(found == &lower.surface, "a press on the nested sheet is the window's");

	/* It goes again. */
	for (link = &client.objects; *link != NULL; ) {
		if (*link == &nested.surface || *link == &nested.top) {
			*link = (*link)->next;
			continue;
		}
		link = &(*link)->next;
	}
}

/* Looks at the mark and says whether it changed since the look before. */
static void
expect_mark(
	const char *what,
	int changed)
{
	static uint64_t before;
	uint64_t mark;

	mark = kwl_record_window_mark(&server);
	check(mark != 0U && (mark != before) == (changed != 0), what);
	before = mark;
}

/* The arrow at the pointer's place in the picture, or the window there. */
static void
expect_cursor(
	const char *what,
	int drawn)
{
	VkExtent2D extent = { 160U, 140U };
	struct colour colour;

	colour = red;
	if (drawn)
		colour = white;
	check(draw_picture(extent, 1), "drawn");
	expect_at(what, extent, 4, 131, colour);
}

/* Hidden from the desktop, the picture is the same. */
static void
case_hidden(
	void)
{
	VkExtent2D extent = { 160U, 140U };

	lower.surface.x = -80;
	sheet.surface.x = -20;
	check(draw_picture(extent, 1), "drawn half off the desktop");
	expect_at("its left side", extent, 5, 5, red);
	expect_at("its right side", extent, 140, 5, red);
	expect_at("its popup there", extent, 105, 35, yellow);
	lower.surface.x = 20;
	sheet.surface.x = 80;

	lower.surface.minimized = 1U;
	check(draw_picture(extent, 1), "drawn minimized");
	expect_at("minimized, its popup", extent, 105, 35, yellow);
	expect_at("minimized, its sheet", extent, 65, 95, magenta);
	lower.surface.minimized = 0U;
}

/* At 125 % the picture is the window's size in pixels, rounded down to even. */
static void
case_scale(
	void)
{
	VkExtent2D extent;
	int error;

	server.scale120 = 150U;
	error = kwl_record_window_ready(&server, &lower.surface, &extent);
	check(error == 0 && extent.width == 200U && extent.height == 174U, "even pixels at 125 %");
	error = kwl_record_window_open(&server, &lower.surface);
	check(error == 0 && draw_picture(extent, 1), "drawn at 125 %");
	expect_at("the sub-surface scaled", extent, 30, 30, green);
	expect_at("the window scaled", extent, 195, 5, red);
	expect_at("the popup scaled", extent, 135, 45, yellow);
	server.scale120 = 0U;
	error = kwl_record_window_open(&server, &lower.surface);
	check(error == 0, "made again at 100 %");
}

/* The frame's own pass is the same with the window's pass before it. */
static void
case_screen(
	void)
{
	static uint8_t without[TARGET_WIDTH * TARGET_HEIGHT * 4U];
	static uint8_t with[TARGET_WIDTH * TARGET_HEIGHT * 4U];

	draw_screen(0, without);
	draw_screen(1, with);
	check(memcmp(without, with, sizeof(without)) == 0, "the frame's picture is unchanged byte for byte");
	check(without[(100U * TARGET_WIDTH + 100U) * 4U] == blue.blue, "the desktop shows the window over it");
}

/* A larger window or another scale ends the recording, a smaller window does not; a window too small is refused. */
static void
case_size(
	void)
{
	VkExtent2D extent = { 160U, 140U };
	VkRect2D rect;
	int error;

	lower.width = 161U;
	stops = 0U;
	check(!draw_picture(extent, 1), "nothing is drawn of another size");
	check(stops == 1U && stop_end == KWL_RECORD_RESIZED, "the recording ends");
	lower.width = 160U;

	/* Another scale. */
	server.scale120 = 150U;
	stops = 0U;
	check(!draw_picture(extent, 1), "nothing is drawn at another scale");
	check(stops == 1U && stop_end == KWL_RECORD_RESIZED, "the recording ends at another scale");
	server.scale120 = 0U;

	/* Smaller, as beside the on-screen keyboard: its own scale at the top left, the plain ground around it. */
	lower.height = 60U;
	stops = 0U;
	check(draw_picture(extent, 1), "drawn while smaller");
	check(stops == 0U, "the recording goes on while smaller");
	expect_at("the smaller window", extent, 150, 5, red);
	expect_at("its sub-surface at its scale", extent, 15, 15, green);
	expect_at("the ground below it", extent, 5, 130, light);
	lower.height = 140U;
	check(draw_picture(extent, 1), "drawn at its size again");
	expect_at("the whole window again", extent, 5, 130, red);

	/* The window geometry bounds it. */
	lower.surface.geometry_set = 1U;
	lower.surface.geometry[0] = 10;
	lower.surface.geometry[1] = 5;
	lower.surface.geometry[2] = 140;
	lower.surface.geometry[3] = 130;
	error = kwl_record_window_rect(&server, &lower.surface, &rect);
	check(error == 0 && rect.offset.x == 30 && rect.offset.y == 25 && rect.extent.width == 140U && rect.extent.height == 130U,
	    "the geometry's part");
	lower.surface.geometry_set = 0U;

	lower.width = 127U;
	error = kwl_record_window_ready(&server, &lower.surface, &extent);
	check(error == ERANGE, "too small");
	lower.width = 160U;

	/* Past the GPU's largest image, and past what the recorder takes. */
	server.gpu_device.max_dimension = 150U;
	error = kwl_record_window_ready(&server, &lower.surface, &extent);
	check(error == E2BIG, "too large for the GPU");
	server.gpu_device.max_dimension = 0U;
	lower.width = 16386U;
	error = kwl_record_window_ready(&server, &lower.surface, &extent);
	check(error == E2BIG, "too large for the recorder");
	lower.width = 160U;
}

/* The window goes while two frames that draw it are in flight. */
static void
case_gone(
	void)
{
	VkExtent2D extent = { 160U, 140U };
	struct kwl_object **link;
	VkCommandBuffer used;
	unsigned index;

	used = command;
	for (index = 0U; index < 2U; index++) {
		command = flying[index];
		check(draw_picture(extent, 0), "given");
	}
	command = used;

	stops = 0U;
	kwl_record_window_gone(&server, &lower.surface);
	check(stops == 1U && stop_end == KWL_RECORD_CLOSED, "the recording ends");
	check(kwl_record_window_shown() == NULL, "the window is let go");

	/* Its surface goes, its memory with it. */
	for (link = &client.objects; *link != NULL; link = &(*link)->next) {
		if (*link == &lower.surface) {
			*link = lower.surface.next;
			break;
		}
	}
	memset(&lower.surface, 0xa5, sizeof(lower.surface));
	check(!draw_picture(extent, 1), "nothing more is drawn");
	MUST(vkQueueWaitIdle(compose.queue));
	kwl_record_window_close(&server);
}

/* The frame's desktop pass, after the window's picture when asked. */
static void
draw_screen(
	int with_window,
	uint8_t *out)
{
	static struct kwl_list list;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkViewport viewport;
	VkRect2D scissor;
	VkDeviceSize offset;
	VkCommandBufferBeginInfo begin;

	kwl_list_reset(&list);
	kwl_compose_bind_forget(&compose);
	if (with_window)
		check(kwl_record_window_draw(&server, &list) != VK_NULL_HANDLE, "the window's pass before the frame's");

	memset(&clear, 0, sizeof(clear));
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = target_pass;
	pass.framebuffer = framebuffer;
	pass.renderArea.extent.width = TARGET_WIDTH;
	pass.renderArea.extent.height = TARGET_HEIGHT;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	kwl_list_begin_render_pass(&list, &pass, VK_SUBPASS_CONTENTS_INLINE);
	kwl_compose_bind_forget(&compose);
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)TARGET_WIDTH;
	viewport.height = (float)TARGET_HEIGHT;
	viewport.maxDepth = 1.0f;
	kwl_list_set_viewport(&list, 0U, 1U, &viewport);
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = TARGET_WIDTH;
	scissor.extent.height = TARGET_HEIGHT;
	kwl_list_set_scissor(&list, 0U, 1U, &scissor);
	offset = 0U;
	kwl_list_bind_vertex_buffers(&list, 0U, 1U, &compose.corners, &offset);
	kwl_compose_surface_quad(&server, &list, &lower.surface, &lower.image, lower.surface.x, lower.surface.y);
	kwl_compose_surface_quad(&server, &list, &upper.surface, &upper.image, upper.surface.x, upper.surface.y);
	kwl_batch_flush(&server, &list);
	kwl_list_end_render_pass(&list);

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	MUST(vkResetCommandBuffer(command, 0U));
	MUST(vkBeginCommandBuffer(command, &begin));
	kwl_list_replay(&list, command);
	{
		VkExtent2D extent = { TARGET_WIDTH, TARGET_HEIGHT };

		copy_and_wait(target, extent);
	}
	memcpy(out, pixels, TARGET_WIDTH * TARGET_HEIGHT * 4U);
}

/* Records the window's picture and, when waiting, reads it back. */
static int
draw_picture(
	VkExtent2D extent,
	int wait)
{
	static struct kwl_list lists[3];
	static unsigned turn;
	struct kwl_list *list;
	VkCommandBufferBeginInfo begin;
	VkSubmitInfo submit;
	VkImage image;

	turn = (turn + 1U) % 3U;
	list = &lists[turn];
	kwl_list_reset(list);
	kwl_compose_bind_forget(&compose);
	image = kwl_record_window_draw(&server, list);
	if (image == VK_NULL_HANDLE)
		return 0;
	check(server.view_width == 0U && server.view_pixels_scale120 == 0U, "the view given back");

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	MUST(vkResetCommandBuffer(command, 0U));
	MUST(vkBeginCommandBuffer(command, &begin));
	kwl_list_replay(list, command);
	if (wait) {
		copy_and_wait(image, extent);
		return 1;
	}
	MUST(vkEndCommandBuffer(command));
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	MUST(vkQueueSubmit(compose.queue, 1U, &submit, VK_NULL_HANDLE));
	return 1;
}

/* Copies an image left to be copied from into the read-back buffer, ends the commands and waits for them. */
static void
copy_and_wait(
	VkImage image,
	VkExtent2D extent)
{
	VkBufferImageCopy copy;
	VkMemoryBarrier barrier;
	VkSubmitInfo submit;
	VkPipelineStageFlags from;

	/* The window's picture is left for the copy by record-window.c; the desktop's by its pass's end. */
	from = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	if (image == target)
		from = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(command, from, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = extent.width;
	copy.imageExtent.height = extent.height;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1U, &copy);
	MUST(vkEndCommandBuffer(command));
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	MUST(vkQueueSubmit(compose.queue, 1U, &submit, VK_NULL_HANDLE));
	MUST(vkQueueWaitIdle(compose.queue));
}

/* A pixel of the picture read back. */
static void
expect_at(
	const char *what,
	VkExtent2D extent,
	int32_t x,
	int32_t y,
	struct colour colour)
{
	const uint8_t *out;
	char name[128];

	out = pixels + ((size_t)y * extent.width + (size_t)x) * 4U;
	snprintf(name, sizeof(name), "%s at %d,%d: %u %u %u, wanted %u %u %u", what, x, y, out[0], out[1], out[2],
	    colour.blue, colour.green, colour.red);
	check(abs((int)out[0] - colour.blue) <= 1 && abs((int)out[1] - colour.green) <= 1 &&
	    abs((int)out[2] - colour.red) <= 1, name);
}

/* The windows, their parts, the pointer and the arrow. */
static void
scene(
	void)
{
	client.server = &server;
	server.clients = &client;
	server.pointer_x = 300;
	server.pointer_y = 10;

	/* The window recorded, its see-through corner, and the one over it. */
	make_window(&lower, 160U, 140U, red, KWL_TOPLEVEL);
	fill_image(&lower.image, 160U, 140U, red, 1U);
	lower.image.draw = KWL_DRAW_ALPHA;
	lower.surface.x = 20;
	lower.surface.y = 20;
	lower.surface.map_order = 1U;
	make_window(&upper, 150U, 130U, blue, KWL_TOPLEVEL);
	upper.surface.x = 60;
	upper.surface.y = 60;
	upper.surface.map_order = 3U;

	/* A sub-surface and two popups of the window; one reaches out of it. */
	make_window(&child, 20U, 20U, green, 0U);
	child.surface.mapped = 0U;
	child.surface.sub_parent = &lower.surface;
	child.surface.sub_above = 1U;
	child.surface.sub_x = 10;
	child.surface.sub_y = 10;
	lower.surface.sub_children = &child.surface;
	make_window(&menu, 30U, 20U, yellow, KWL_POPUP);
	menu.surface.mapped = 0U;
	menu.top.popup_parent = &lower.surface;
	menu.top.popup_x = 100;
	menu.top.popup_y = 30;
	menu.top.popup_order = 1U;
	make_window(&edge, 30U, 20U, yellow, KWL_POPUP);
	edge.surface.mapped = 0U;
	edge.top.popup_parent = &lower.surface;
	edge.top.popup_x = 150;
	edge.top.popup_y = 70;
	edge.top.popup_order = 2U;

	/* Its sheet, and a popup of the window over it lying over the window recorded. */
	make_window(&sheet, 40U, 30U, magenta, KWL_TOPLEVEL);
	sheet.surface.parent_window = &lower.surface;
	sheet.surface.x = 80;
	sheet.surface.y = 110;
	sheet.surface.map_order = 2U;
	make_window(&other_menu, 10U, 10U, cyan, KWL_POPUP);
	other_menu.surface.mapped = 0U;
	other_menu.top.popup_parent = &upper.surface;
	other_menu.top.popup_x = 5;
	other_menu.top.popup_y = 5;
	other_menu.top.popup_order = 3U;

	/* The compositor's arrow. */
	fill_image(&arrow, 8U, 8U, white, 0U);

	/* A drag's icon, ten units off the pointer, of no window. */
	other_client.server = &server;
	fill_image(&drag_icon.image, 20U, 20U, cyan, 0U);
	drag_icon.width = 20U;
	drag_icon.height = 20U;
	drag_icon.surface.kind = KWL_SURFACE;
	drag_icon.surface.client = &client;
	drag_icon.surface.current = &drag_icon.buffer;
	drag_icon.surface.shm_image = &drag_icon.image;
	drag_icon.surface.offset_x = 10;
	drag_icon.surface.offset_y = 10;
	drag_icon.buffer.client = &client;
	drag_icon.buffer.shm = (void *)&drag_icon;
}

/* A surface with a buffer and an image of one colour, a toplevel, a popup or neither. */
static void
make_window(
	struct window *window,
	uint32_t width,
	uint32_t height,
	struct colour colour,
	uint32_t kind)
{
	fill_image(&window->image, width, height, colour, 0U);
	window->width = width;
	window->height = height;
	window->surface.kind = KWL_SURFACE;
	window->surface.client = &client;
	window->surface.current = &window->buffer;
	window->surface.shm_image = &window->image;
	window->surface.mapped = 1U;
	window->buffer.client = &client;
	window->buffer.shm = (void *)window;
	link_object(&window->surface);
	if (kind == 0U)
		return;
	window->surface.role = &window->role;
	window->role.top = &window->top;
	window->top.kind = kind;
	window->top.client = &client;
	window->top.surface = &window->surface;
	link_object(&window->top);
}

/* Puts an object on the client's list. */
static void
link_object(
	struct kwl_object *object)
{
	object->next = client.objects;
	client.objects = object;
}

/* A host image of one colour, its alpha full but in a corner when asked. */
static void
fill_image(
	struct kwl_import *image,
	uint32_t width,
	uint32_t height,
	struct colour colour,
	unsigned clear_corner)
{
	VkCommandBufferBeginInfo begin;
	VkMemoryBarrier barrier;
	VkImageCopy copy;
	VkSubmitInfo submit;
	unsigned char *row;
	uint32_t x;
	uint32_t y;

	memset(image, 0, sizeof(*image));
	MUST(kwl_host_image_create(&compose, width, height, compose.sampler, image));
	image->draw = KWL_DRAW_OPAQUE;
	for (y = 0U; y < height; y++) {
		row = (unsigned char *)image->map + (size_t)y * image->row_pitch;
		for (x = 0U; x < width; x++) {
			row[x * 4U] = colour.blue;
			row[x * 4U + 1U] = colour.green;
			row[x * 4U + 2U] = colour.red;
			row[x * 4U + 3U] = 255U;
			if (clear_corner && x >= width - 20U && y >= height - 20U)
				memset(&row[x * 4U], 0, 4U);
		}
	}

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	MUST(vkResetCommandBuffer(command, 0U));
	MUST(vkBeginCommandBuffer(command, &begin));
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.srcSubresource.layerCount = 1U;
	copy.dstSubresource = copy.srcSubresource;
	copy.extent.width = width;
	copy.extent.height = height;
	copy.extent.depth = 1U;
	vkCmdCopyImage(command, image->staging, VK_IMAGE_LAYOUT_GENERAL, image->image, VK_IMAGE_LAYOUT_GENERAL, 1U, &copy);
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
	MUST(vkEndCommandBuffer(command));
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &command;
	MUST(vkQueueSubmit(compose.queue, 1U, &submit, VK_NULL_HANDLE));
	MUST(vkQueueWaitIdle(compose.queue));
}

/*
 * The host's software Vulkan, and the compositor's own layouts, sets,
 * samplers and pipelines on it.
 */
static void
setup(
	void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance_info;
	VkDeviceQueueCreateInfo queue_info;
	VkDeviceCreateInfo device_info;
	VkCommandBufferAllocateInfo allocate;
	VkQueueFamilyProperties families[16];
	uint32_t count;
	uint32_t index;
	float priority;
	const char *surface_extension = "VK_KHR_surface";
	const char *swapchain_extension = "VK_KHR_swapchain";

	/* The output's pass leaves its image to be presented. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&instance_info, 0, sizeof(instance_info));
	instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance_info.pApplicationInfo = &application;
	instance_info.enabledExtensionCount = 1U;
	instance_info.ppEnabledExtensionNames = &surface_extension;
	MUST(vkCreateInstance(&instance_info, NULL, &compose.instance));
	count = 1U;
	(void)vkEnumeratePhysicalDevices(compose.instance, &count, &compose.physical);
	if (count == 0U) {
		printf("wayland-record-window-host-test: no Vulkan device\n");
		exit(1);
	}

	/* A queue that draws. */
	count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(compose.physical, &count, families);
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U) {
			compose.family = index;
			break;
		}
	}
	priority = 1.0f;
	memset(&queue_info, 0, sizeof(queue_info));
	queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue_info.queueFamilyIndex = compose.family;
	queue_info.queueCount = 1U;
	queue_info.pQueuePriorities = &priority;
	memset(&device_info, 0, sizeof(device_info));
	device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device_info.queueCreateInfoCount = 1U;
	device_info.pQueueCreateInfos = &queue_info;
	device_info.enabledExtensionCount = 1U;
	device_info.ppEnabledExtensionNames = &swapchain_extension;
	MUST(vkCreateDevice(compose.physical, &device_info, NULL, &compose.device));
	vkGetDeviceQueue(compose.device, compose.family, 0U, &compose.queue);

	/* The compositor's own objects. */
	compose.format = VK_FORMAT_B8G8R8A8_UNORM;
	MUST(compose_objects(&compose));
	MUST(compose_pass(&compose));
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = compose.pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	MUST(vkAllocateCommandBuffers(compose.device, &allocate, &command));
	allocate.commandBufferCount = 2U;
	MUST(vkAllocateCommandBuffers(compose.device, &allocate, flying));

	/* The server's plane is the target, at 100 %. */
	server.compose = &compose;
	server.width = TARGET_WIDTH;
	server.height = TARGET_HEIGHT;
	compose.scissor_now.extent.width = TARGET_WIDTH;
	compose.scissor_now.extent.height = TARGET_HEIGHT;
	compose.pass_area = compose.scissor_now;
	setup_target();
}

/* The image drawn into, in a pass like the compositor's own (so its pipelines are compatible), and its read-back buffer. */
static void
setup_target(
	void)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo pass;
	VkImageCreateInfo image;
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo frame;
	VkBufferCreateInfo buffer;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkDeviceMemory memory;
	void *map;

	memset(&attachment, 0, sizeof(attachment));
	attachment.format = compose.format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	memset(&reference, 0, sizeof(reference));
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0U;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	pass.attachmentCount = 1U;
	pass.pAttachments = &attachment;
	pass.subpassCount = 1U;
	pass.pSubpasses = &subpass;
	pass.dependencyCount = 1U;
	pass.pDependencies = &dependency;
	MUST(vkCreateRenderPass(compose.device, &pass, NULL, &target_pass));

	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = compose.format;
	image.extent.width = TARGET_WIDTH;
	image.extent.height = TARGET_HEIGHT;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	MUST(vkCreateImage(compose.device, &image, NULL, &target));
	vkGetImageMemoryRequirements(compose.device, target, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_for(requirements.memoryTypeBits, 0U);
	MUST(vkAllocateMemory(compose.device, &allocate, NULL, &memory));
	MUST(vkBindImageMemory(compose.device, target, memory, 0U));
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = target;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = compose.format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	MUST(vkCreateImageView(compose.device, &view, NULL, &target_view));
	memset(&frame, 0, sizeof(frame));
	frame.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	frame.renderPass = target_pass;
	frame.attachmentCount = 1U;
	frame.pAttachments = &target_view;
	frame.width = TARGET_WIDTH;
	frame.height = TARGET_HEIGHT;
	frame.layers = 1U;
	MUST(vkCreateFramebuffer(compose.device, &frame, NULL, &framebuffer));

	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = TARGET_WIDTH * TARGET_HEIGHT * 4U;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	MUST(vkCreateBuffer(compose.device, &buffer, NULL, &readback));
	vkGetBufferMemoryRequirements(compose.device, readback, &requirements);
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = memory_for(requirements.memoryTypeBits,
	    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	MUST(vkAllocateMemory(compose.device, &allocate, NULL, &readback_memory));
	MUST(vkBindBufferMemory(compose.device, readback, readback_memory, 0U));
	MUST(vkMapMemory(compose.device, readback_memory, 0U, VK_WHOLE_SIZE, 0U, &map));
	pixels = map;
}

/* A memory type the object accepts with the wanted properties. */
static uint32_t
memory_for(
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	vkGetPhysicalDeviceMemoryProperties(compose.physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) != 0U && (properties.memoryTypes[index].propertyFlags & wanted) == wanted)
			return index;
	}
	printf("wayland-record-window-host-test: no memory type\n");
	exit(1);
}

/* Stops the run when a Vulkan call failed. */
static void
must(
	VkResult result,
	const char *what,
	int line)
{
	if (result == VK_SUCCESS)
		return;
	printf("wayland-record-window-host-test: %s failed (%d) at line %d\n", what, (int)result, line);
	exit(1);
}

/* Counts a check and names the one that failed. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL %s\n", name);
}

/* The frame's fence type the compositor asks its OS layer for, which this run does not export. */
VkExternalFenceHandleTypeFlagBits
kl_backend_gpu_frame_fence_type(
	void)
{
	return (VkExternalFenceHandleTypeFlagBits)0;
}

/* A surface's size, played: the test's window's. */
void
kwl_surface_size(
	const struct kwl_object *surface,
	uint32_t *width,
	uint32_t *height)
{
	const struct window *window;

	window = (const struct window *)(const void *)surface;
	*width = window->width;
	*height = window->height;
}

/* The whole buffer. */
void
kwl_viewport_source(
	const struct kwl_object *surface,
	float *uv)
{
	(void)surface;
	opacity_drawn = server.window_opacity;
	uv[0] = 0.0f;
	uv[1] = 0.0f;
	uv[2] = 1.0f;
	uv[3] = 1.0f;
}

/* A sheet is a window whose parent is set. */
struct kwl_object *
kwl_sheet_parent(
	const struct kwl_object *surface)
{
	if (surface == NULL || surface->dead || !surface->mapped)
		return NULL;
	return surface->parent_window;
}

/* No screenshot waits for a head's picture, and none is copied. */
int
kwl_screenshot_waiting(void)
{
	return 0;
}

void
kwl_screenshot_record_head(
	struct kwl_server *desktop,
	struct kwl_list *command,
	unsigned index)
{
	(void)desktop;
	(void)command;
	(void)index;
}

/* No wallpaper, and no system dialog's darkening on a second display. */
const struct kwl_import *
kwl_glass_wallpaper(
	struct kwl_server *desktop)
{
	(void)desktop;
	return NULL;
}

void
kwl_admin_ask_draw_head(
	struct kwl_server *desktop,
	struct kwl_list *command)
{
	(void)desktop;
	(void)command;
}

void
kwl_key_ask_draw_head(
	struct kwl_server *desktop,
	struct kwl_list *command)
{
	(void)desktop;
	(void)command;
}

void
kwl_confirm_ask_draw_head(
	struct kwl_server *desktop,
	struct kwl_list *command)
{
	(void)desktop;
	(void)command;
}

/* App Home shut. */
float
kwl_home_progress(
	struct kwl_server *desktop)
{
	(void)desktop;
	return 0.0f;
}

/* No video plane. */
int
kwl_overlay_video_boxes(
	struct kwl_server *desktop,
	struct kwl_object *top,
	struct kwl_object *video,
	struct kwl_overlay_box *source,
	struct kwl_overlay_box *destination)
{
	(void)desktop;
	(void)top;
	(void)video;
	(void)source;
	(void)destination;
	return 0;
}

/* The compositor's arrow as it is, at every scale. */
const struct kwl_import *
kwl_cursor_scaled(
	struct kwl_server *desktop,
	const struct kwl_import *image,
	unsigned scale120)
{
	(void)desktop;
	(void)scale120;
	return image;
}

int
kwl_cursor_client_shown(
	struct kwl_server *desktop)
{
	(void)desktop;
	return 0;
}

int
kwl_system_dialog_showing(
	void)
{
	return dialog_shows;
}

/* No rest of a security key's PIN. */
int
kwl_key_view_draining(
	struct kwl_server *desktop)
{
	(void)desktop;
	return 0;
}

/* No password field of an application, and an ordinary text field focused. */
int
kwl_text_input_secret(
	struct kwl_server *desktop)
{
	(void)desktop;
	return 0;
}

int
kwl_text_input_enabled(
	struct kwl_server *desktop)
{
	(void)desktop;
	return 1;
}

int
kwl_network_secret(
	void)
{
	return 0;
}

/* The on-screen keyboard, played: it shows when a test says so, over every point. */
int
kwl_keyboard_at(
	int32_t x,
	int32_t y)
{
	(void)x;
	(void)y;
	return keyboard_shows;
}

int
kwl_keyboard_showing(
	void)
{
	return keyboard_shows;
}

/* The compositor's screens a test opens: a menu, and the others shut. */
int
kwl_menu_is_open(
	void)
{
	return menu_shows;
}

int
kwl_network_is_open(
	void)
{
	return 0;
}

int
kwl_bluetooth_is_open(
	void)
{
	return 0;
}

int
kwl_cloud_is_open(
	void)
{
	return 0;
}

int
kwl_power_menu_is_open(
	void)
{
	return 0;
}

int
kwl_volume_is_open(
	void)
{
	return 0;
}

int
kwl_status_panel_is_open(
	void)
{
	return 0;
}

int
kwl_arrange_showing(
	struct kwl_server *desktop)
{
	(void)desktop;
	return 0;
}

int
kwl_notify_log_showing(
	void)
{
	return 0;
}

int
kwl_bluetooth_ask_showing(
	void)
{
	return 0;
}

int
kwl_power_dialog_showing(
	struct kwl_server *desktop)
{
	(void)desktop;
	return power_shows;
}

int
kwl_bridge_cursor_takes(
	const struct kwl_server *desktop)
{
	(void)desktop;
	return 0;
}

int
kwl_scanout_cursor_hidden(
	struct kwl_server *desktop)
{
	(void)desktop;
	return 0;
}

/* The recording's stops record-window.c asks. */
void
kwl_record_stop(
	struct kwl_server *desktop,
	enum kwl_record_end end)
{
	(void)desktop;
	stops++;
	stop_end = end;
}

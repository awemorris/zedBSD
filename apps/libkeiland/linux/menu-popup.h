/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The popups that show a context menu of the layer for a plain Wayland
 * compositor: one xdg_popup of shared memory for each level of the menu, the
 * records of them, and what the files that open a menu (menu-popup.c), make
 * its surfaces (menu-surface.c), draw them (menu-paint.c), drive them with the
 * pointer (menu-input.c) and with the keys (menu-keys.c) share.  A
 * window's menu state is made at its first context menu and lives as long as
 * its title bar's record (chrome-private.h), which hands it the pointer's
 * events; while a menu is open it takes the program's inputs (menu-keys.c)
 * and holds the window's text input.  Only the window's thread touches it.
 */

#ifndef KEIUI_MENU_POPUP_H
#define KEIUI_MENU_POPUP_H

#include "apps/libkeiland/linux/chrome-private.h"
#include "apps/libkeiland/linux/menu-private.h"

/* The size a menu's labels and shortcuts are measured and drawn at. */
#define MENU_TEXT_SIZE	14U

/* The buffers a popup is drawn into, one while the compositor reads the other. */
#define MENU_BUFFERS	2

/* The bytes of the bits of the keys a menu took, and so the key codes it remembers (all that the keyboard's own keys have). */
#define MENU_TAKEN	32

/*
 * One level of a context menu that is open: the popup that shows the items of
 * one parent.  It lives from its opening to its closing, at its place in its
 * menu state's array; a popup holds IDs, not pointers to items, because a
 * change of the menu moves them.
 */
struct menu_popup {
	struct keiui_menus *menus;

	/* The surface, its xdg_surface and xdg_popup, the viewport that shows it at its logical size, and its buffers. */
	struct wl_surface *surface;
	struct xdg_surface *role;
	struct xdg_popup *popup;
	struct wp_viewport *viewport;
	struct keiui_shm_buffer buffers[MENU_BUFFERS];

	uint32_t parent;	/* The item whose children it shows; KL_MENU_ROOT for the first level. */
	uint32_t selected;	/* The row under the pointer; 0 for none. */

	/* Its content's place, from the top left of the window's geometry, and the size it is shown at. */
	int x;
	int y;
	int width;
	int height;

	/* The size its rows asked for, which a change of the menu is compared with; the shown height may be less. */
	int wanted;
	int full;

	int scroll;		/* How far its rows are moved up. */
	unsigned configured;	/* 1 once the compositor configured it, and it may be drawn. */
	unsigned dirty;		/* 1 when it is to be drawn again. */
};

/*
 * The surface of a popup that was closed, kept until the compositor has
 * answered a sync, so that the keyboard's leave of it still names a surface
 * of the window.  It lives until the answer or until the window goes.
 */
struct menu_closing {
	struct keiui_menus *menus;
	struct wl_surface *surface;
	struct wl_callback *sync;
	struct menu_closing *next;
};

/*
 * One context menu as the program holds it, from kl_menu_popup to
 * kl_context_menu_destroy.  Once its popups are closed it names no menu
 * state any more.
 */
struct kl_context_menu {
	const struct kl_context_menu_listener *listener;
	void *data;
	struct keiui_menus *menus;	/* Where it is open; NULL once closed. */
	int *destroyed;			/* Set to 1 when the program destroys it while a choice is told; NULL otherwise. */
};

/*
 * The menu state of one window, from its first context menu to the end of its
 * title bar's record: the menu shown, its open popups, where the pointer is
 * among them, and what is left of the popups closed.
 */
struct keiui_menus {
	struct keiui_chrome *chrome;

	/* The menu and the context menu open (NULL for none), and the menu's count of changes as the popups show it. */
	const struct kl_menu *menu;
	struct kl_context_menu *context;
	unsigned changes;

	struct menu_popup popups[MENU_LEVELS];
	unsigned depth;		/* The popups open, from the first. */

	/* The popup the pointer is on (-1: none), and where on its surface. */
	int over;
	double pointer_x;
	double pointer_y;

	/*
	 * The pointer's place as it was last known, from the top left of the
	 * window's geometry (a popup that appears under a pointer that did not
	 * move selects nothing), and the place and time of the opening and
	 * whether the pointer went away from it or pressed on the menu since (a
	 * release right after the opening chooses nothing).
	 */
	int known;
	double seen_x;
	double seen_y;
	double open_x;
	double open_y;
	uint64_t opened_us;
	int moved;

	/* A press outside the menu that closed it, whose press and release the program does not see: 1 for the press to come, 2 for the release. */
	unsigned swallow;
	uint32_t swallow_serial;
	uint32_t swallow_button;

	struct menu_closing *closing;

	/*
	 * The keyboard while a menu is open and until it is settled: the keys
	 * taken (a bit for each code, whose releases are taken too), the closed
	 * popups whose sync is waited for and those answered since the last
	 * update, and whether the last focus taken was lost (the window is told
	 * so once the popups are settled).
	 */
	uint8_t taken[MENU_TAKEN];
	unsigned settling;
	unsigned settled;
	unsigned lost;

	/* The wheel over the popups: whether the frame's source sends pixels (a touch pad's fingers), and the part of a pixel not scrolled yet. */
	unsigned axis_pixels;
	double wheel_rest;

	/* The next menu state of the process (menu-popup.c's list). */
	struct keiui_menus *next;
};

/*
 * The menu state of a window (menu-popup.c): made, given back, brought up to
 * date at each dispatch and its popups drawn again where needed (1: the
 * program was told the menu closed, and the menus may be gone), and whether a
 * surface is one of its popups'.
 */
struct keiui_menus *keiui_menus_create(struct keiui_chrome *chrome);
void keiui_menus_destroy(struct keiui_menus *menus);
int keiui_menus_update(struct keiui_menus *menus);
int keiui_menus_draw(struct keiui_menus *menus);
int keiui_menus_owns(const struct keiui_menus *menus, const struct wl_surface *surface);

/* Closes the popups from a level on, opens a submenu, closes every popup and hands the context menu over, and closes with the program told (menu-popup.c). */
void keiui_menus_close(struct keiui_menus *menus, unsigned level);
void keiui_menus_open_child(struct keiui_menus *menus, unsigned level, uint32_t id);
struct kl_context_menu *keiui_menus_detach(struct keiui_menus *menus);
void keiui_menus_finish(struct keiui_menus *menus);

/* Measures the size the popup of a parent asks for (menu-popup.c). */
void keiui_menus_size(const struct keiui_menus *menus, uint32_t parent, int *width, int *height);

/* The surfaces (menu-surface.c): a popup opened at the next level (0 or an errno value) or taken down, and the closed ones' waits given up. */
int keiui_menu_surface_open(struct keiui_menus *menus, uint32_t parent, struct xdg_surface *parent_role, const struct kl_rect *anchor, uint32_t serial);
void keiui_menu_surface_close(struct keiui_menus *menus, struct menu_popup *popup);
void keiui_menu_surface_forget(struct keiui_menus *menus);

/* Draws a popup that is to be drawn again (menu-paint.c). */
void keiui_menu_paint(struct menu_popup *popup);

/*
 * The pointer over the popups (menu-input.c).  Each reports 1 when the event
 * is the menu's; enter reports 2 when the menu is its own and the program was
 * told that it closed, so that nothing of the title bar may be touched after.
 * The button is told whether the pointer is on the program's
 * page rather than on the bar or a strip; the wheel scrolls the popup under
 * the pointer.  Choose is what a release or a key on a row does.
 */
int keiui_menus_enter(struct keiui_menus *menus, const struct wl_surface *surface, double x, double y);
int keiui_menus_leave(struct keiui_menus *menus, const struct wl_surface *surface);
int keiui_menus_motion(struct keiui_menus *menus, double x, double y);
int keiui_menus_button(struct keiui_menus *menus, uint32_t serial, uint32_t button, int pressed, int on_page);
void keiui_menus_axis(struct keiui_menus *menus, uint32_t axis, double value);
void keiui_menus_axis_source(struct keiui_menus *menus, uint32_t source);
void keiui_menus_frame(struct keiui_menus *menus);
void keiui_menus_choose(struct keiui_menus *menus, unsigned level, uint32_t id);

/*
 * The program's inputs on their way out of its queue (menu-keys.c): 1 when
 * the input is the menu's, its keys carried out, and not the program's.
 */
int keiui_menus_take(struct keiui_menus *menus, const struct kl_window_event *event);

/* Forgets a menu where a window's place for a menu holds it, and parts a window's place from a window that goes (menu-window.c). */
void keiui_window_menus_forget(const struct kl_menu *menu);
void keiui_window_menu_part(struct keiui_chrome *chrome);

#endif

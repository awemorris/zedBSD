/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window as drawn.
 */

#include "view.h"

#include <string.h>

/*
 * Not written yet.
 */
int
calc_view_init(
	struct calc_view *view)
{
	/* Not written yet. */
	memset(view, 0, sizeof(*view));

	return 0;
}

/*
 * Not written yet.
 */
void
calc_view_release(
	struct calc_view *view)
{
	/* Not written yet. */
	(void)view;
}

/*
 * Not written yet.
 */
void
calc_view_layout(
	struct calc_view *view,
	const struct kl_style *style,
	int width,
	int height)
{
	/* Not written yet. */
	(void)style;
	calc_layout_make(&view->layout, width, height, 10);
}

/*
 * Not written yet.
 */
void
calc_view_draw(
	struct calc_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	struct calc_engine *engine,
	uint64_t now_us)
{
	/* Not written yet. */
	(void)view;
	(void)style;
	(void)engine;
	kl_ui_begin(ui, now_us);
	kl_ui_end(ui, now_us);
}

/*
 * Not written yet.
 */
void
calc_view_message(
	struct calc_view *view,
	const char *words,
	uint64_t now_us)
{
	/* Not written yet. */
	(void)view;
	(void)words;
	(void)now_us;
}

/*
 * Not written yet.
 */
int
calc_view_wait(
	const struct calc_view *view,
	uint64_t now_us)
{
	/* Not written yet. */
	(void)view;
	(void)now_us;

	return -1;
}

/*
 * Not written yet.
 */
size_t
calc_view_panels(
	const struct calc_view *view,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	/* Not written yet. */
	(void)view;
	(void)panels;
	(void)capacity;

	return 0;
}

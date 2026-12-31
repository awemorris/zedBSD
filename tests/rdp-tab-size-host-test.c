/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for display dimension checks in mikuterm's RDP tab and
 * software decoder wrapper (rdp-tab.c and rdp-h264sw.c).
 */

#include "apps/terminal/common/mikuterm.h"
#include "apps/terminal/common/rdp-decoder.h"
#include "apps/terminal/common/rdp-tab.h"

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_tab_dimensions(void);
static void test_decoder_dimensions(void);

/*
 * Stubs for host-only execution without the full terminal display stack.
 */
int
kl_app_post(
	struct kl_app *app,
	uint32_t code,
	void *data)
{
	(void)app;
	(void)code;
	(void)data;
	return 0;
}

/*
 * The clock stands still.
 */
uint64_t
kl_clock_us(void)
{
	return 0U;
}

/*
 * The terminal's log lines are not shown.
 */
void
mikuterm_log(
	const char *format,
	...)
{
	va_list ap;

	/* Takes the arguments and writes nothing. */
	va_start(ap, format);
	va_end(ap);
	(void)format;
}

/*
 * There is no cursor to hide.
 */
void
terminal_window_set_cursor_hidden(
	struct terminal_window *window,
	int hidden)
{
	(void)window;
	(void)hidden;
}

/*
 * Runs the RDP tab and decoder dimension range tests.
 */
int
main(void)
{
	test_tab_dimensions();
	test_decoder_dimensions();
	printf("rdp-tab-size-host-test: PASS\n");

	/* Succeeded: both checks passed. */
	return 0;
}

/* Verifies dimension range checks in rdp_tab_create, rdp_tab_put_frame, and resize. */
static void
test_tab_dimensions(void)
{
	struct rdp_tab *tab;
	uint32_t frame[16];
	uint32_t canvas[16];
	struct terminal_view_state vst;
	uint32_t rw;
	uint32_t rh;
	size_t i;

	/* Rejects out-of-range initial dimensions. */
	tab = NULL;
	assert(rdp_tab_create("127.0.0.1", 8193U, 720U, 1, NULL, 1U, &tab) == EINVAL);
	assert(tab == NULL);
	assert(rdp_tab_create("127.0.0.1", 1280U, 8193U, 1, NULL, 1U, &tab) == EINVAL);
	assert(tab == NULL);
	assert(rdp_tab_create("127.0.0.1", 0x80000000U, 0x80000000U, 1, NULL, 1U, &tab) == EINVAL);
	assert(tab == NULL);

	/* Accepts valid dimensions and rejects out-of-range frames. */
	assert(rdp_tab_create("127.0.0.1", 4U, 4U, 1, NULL, 1U, &tab) == 0);
	for (i = 0U; i < 16U; i++)
		frame[i] = 0xFF112233U;

	/* A frame of the tab's size is kept; an empty or too large one is refused. */
	assert(rdp_tab_put_frame(tab, frame, 4U, 4U) == 0);
	assert(rdp_tab_put_frame(tab, frame, 0U, 4U) == EINVAL);
	assert(rdp_tab_put_frame(tab, frame, 4U, 0U) == EINVAL);
	assert(rdp_tab_put_frame(tab, frame, 8193U, 1U) == EINVAL);
	assert(rdp_tab_put_frame(tab, frame, 1U, 8193U) == EINVAL);
	assert(rdp_tab_put_frame(tab, frame, 0x80000000U, 0x80000000U) == EINVAL);

	/* Draws the retained valid frame cleanly after rejected updates. */
	memset(&vst, 0, sizeof(vst));
	assert(tab->connection.ops->view->draw(&tab->connection, &vst, canvas, 4U, 4U) == 0);
	assert(canvas[0] == 0xFF112233U);
	assert(canvas[15] == 0xFF112233U);

	/* Bounds queued resize requests to the supported maximum. */
	assert(tab->connection.ops->resize(&tab->connection, 80U, 24U, 9000U, 9000U) == 0);
	assert(rdp_tab_take_resize(tab, &rw, &rh) == 1);
	assert(rw <= 8192U && rh <= 8192U);
	tab->connection.ops->close(&tab->connection);
}

/* Verifies output dimension range checks in the software H.264 decoder wrapper. */
static void
test_decoder_dimensions(void)
{
	static const uint8_t sps_pps[] = {
		0x00U, 0x00U, 0x00U, 0x01U, 0x67U, 0x42U, 0xC0U, 0x1EU,
		0xD9U, 0x00U, 0xA0U, 0x47U, 0xFEU, 0x88U,
		0x00U, 0x00U, 0x00U, 0x01U, 0x68U, 0xCEU, 0x38U, 0x80U
	};
	void *ctx;
	uint32_t pixels[4];
	uint32_t dw;
	uint32_t dh;

	/* The software decoder starts, and refuses a picture of an unusable size. */
	ctx = NULL;
	assert(rdp_h264sw_decoder_ops.create(&ctx) == 0);
	assert(ctx != NULL);
	dw = 0U;
	dh = 0U;
	assert(rdp_h264sw_decoder_ops.decode(ctx, sps_pps, sizeof(sps_pps),
					     pixels, 8193U, 4U, &dw, &dh) == EINVAL);
	assert(rdp_h264sw_decoder_ops.decode(ctx, sps_pps, sizeof(sps_pps),
					     pixels, 4U, 8193U, &dw, &dh) == EINVAL);
	rdp_h264sw_decoder_ops.destroy(ctx);
}

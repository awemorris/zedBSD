/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The screen's recording as the compositor runs it: a panel chooses what a
 * recording takes (record-panel.c), a recording begins with that, /usr/libexec/keiland-recorder is started and a count of
 * three shows; once the count is over the frames drawn are copied into the
 * slots the recorder gives (record-pictures.c), and Shift+Super+R, the lock, a
 * sleep, a change of the output, a lost GPU or a nearly full disk ends it.
 * The file is the recorder's; the compositor only says how it ended.
 *
 * Only the main thread calls these.  Nothing here waits for the recorder,
 * the disk or the GPU, but where waiting is allowed: the GPU's loss and the
 * session's end.
 */

#ifndef KWL_RECORD_H
#define KWL_RECORD_H

#include "kwl.h"
#include "draw-list.h"

#include <vulkan/vulkan.h>

#include <stdint.h>
#include <stdio.h>

/* What a recording's pictures are of: the whole display, a rectangle of it, or one window (the setting recording.range). */
#define KWL_RECORD_SCREEN	0U
#define KWL_RECORD_AREA		1U
#define KWL_RECORD_WINDOW	2U

/*
 * What a recording is asked to take: the system's sound, the microphone, the
 * display's own size, and the whole display, a rectangle of it or a window.
 * area is that rectangle in the display's pixels and window that window, each
 * only read when range says so.
 */
struct kwl_record_choice {
	unsigned sound;
	unsigned microphone;
	unsigned full;
	unsigned range;
	VkRect2D area;
	struct kwl_object *window;
};

/*
 * Where the recording is, as the person sees it: none, waiting for the output
 * or counting, taking pictures, or saving the file.
 */
enum kwl_record_phase {
	KWL_RECORD_IDLE = 0,
	KWL_RECORD_COUNTING,
	KWL_RECORD_RUNNING,
	KWL_RECORD_SAVING
};

/*
 * Formats a recording's length as the bar's mark and the notification say it:
 * mm:ss below an hour, h:mm:ss from an hour.
 */
static inline void
kwl_record_time_text(
	uint64_t seconds,
	char *text,
	size_t size)
{
	/* Hours appear only once there is one. */
	if (seconds >= 3600U) {
		(void)snprintf(text, size, "%llu:%02u:%02u", (unsigned long long)(seconds / 3600U), (unsigned)(seconds / 60U % 60U), (unsigned)(seconds % 60U));
		return;
	}

	/* Under an hour: minutes and seconds. */
	(void)snprintf(text, size, "%02u:%02u", (unsigned)(seconds / 60U), (unsigned)(seconds % 60U));
}

/*
 * Why a recording stops when it is not the person who stops it; the first
 * reason stays, and the notification says it.
 */
enum kwl_record_end {
	KWL_RECORD_BY_USER = 0,
	KWL_RECORD_LOCKED,
	KWL_RECORD_SLEEP,
	KWL_RECORD_DISPLAY,
	KWL_RECORD_GPU,
	KWL_RECORD_DISK,
	KWL_RECORD_RESIZED,
	KWL_RECORD_CLOSED
};

void kwl_record_toggle(struct kwl_server *server, const char *why);
int kwl_record_begin(struct kwl_server *server, const struct kwl_record_choice *choice);
void kwl_record_cancel(struct kwl_server *server, const char *why);
unsigned kwl_record_count(void);
unsigned kwl_record_phase(void);
int kwl_record_area(VkRect2D *area);
void kwl_record_stop(struct kwl_server *server, enum kwl_record_end end);
int kwl_record_holds(struct kwl_server *server);
void kwl_record_woke(struct kwl_server *server);
int kwl_record_active(void);
int kwl_record_busy(void);
int kwl_record_wants_frames(void);
void kwl_record_draw(struct kwl_server *server, struct kwl_list *command, VkImage source, VkImageLayout layout);
void kwl_record_draw_window(struct kwl_server *server, struct kwl_list *command);
void kwl_record_frame_done(struct kwl_server *server, unsigned grab, int failed);
void kwl_record_tick(struct kwl_server *server, uint64_t now);
int kwl_record_child_ended(struct kwl_server *server, long child, int status);
void kwl_record_gpu_gone(struct kwl_server *server);
void kwl_record_output_changed(struct kwl_server *server);
void kwl_record_finish(struct kwl_server *server);

/*
 * What the bar's mark shows (recording-bar.c): whether it shows (from the
 * start of the pictures to the end of the recording), how long the file is so
 * far and whether it is being saved.
 */
int kwl_record_elapsed(uint64_t now, uint64_t *milliseconds, int *saving);

/*
 * How many of the sound service's recordings of what is played are the
 * recorder's own (0 or 1).  It counts from the START that asks for the sound
 * until a second after the recording's end; *until is then when it stops
 * counting (0 while it has no set end, or does not count).
 */
unsigned kwl_record_own_monitors(uint64_t now, uint64_t *until);

/* Tells whether a notification is one of the recording's own (notify-popup.c). */
int kwl_record_notice(uint32_t id);

/*
 * Whether this machine can record: 1, 0, or -1 while the probe has not
 * answered.  kwl_record_probe starts the recorder as a probe when the answer
 * is not known (once a session, and again after a probe that did not answer
 * or a lost GPU).
 */
int kwl_record_available(struct kwl_server *server);
void kwl_record_probe(struct kwl_server *server);

/*
 * The recording's panel and the count of three (record-panel.c), on the
 * display that has the bar.
 */
void kwl_record_panel_open(struct kwl_server *server, const char *via);
void kwl_record_panel_dismiss(struct kwl_server *server, const char *via);
int kwl_record_panel_is_open(void);
int kwl_record_panel_covers(void);
unsigned kwl_record_panel_open_output(void);
int kwl_record_panel_showing(void);
int kwl_record_panel_spreads(void);
int kwl_record_panel_box(struct kwl_server *server, struct kwl_overlay_box *box);
void kwl_record_panel_draw(struct kwl_server *server, struct kwl_list *command);
int kwl_record_panel_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_record_panel_motion(struct kwl_server *server);
int kwl_record_panel_key(struct kwl_server *server, uint32_t key, uint32_t state);
void kwl_record_panel_tick(struct kwl_server *server);

#endif

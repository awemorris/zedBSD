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
 * slots the recorder gives (record-pictures.c), and Shift+Super+R, a change of
 * the output or a lost GPU ends it.  The file is the recorder's; the
 * compositor only says how it ended.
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

/* What a recording is asked to take: the system's sound, the microphone, and the display's own size. */
struct kwl_record_choice {
	unsigned sound;
	unsigned microphone;
	unsigned full;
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

void kwl_record_toggle(struct kwl_server *server, const char *why);
int kwl_record_begin(struct kwl_server *server, const struct kwl_record_choice *choice);
void kwl_record_cancel(struct kwl_server *server, const char *why);
unsigned kwl_record_count(void);
unsigned kwl_record_phase(void);
void kwl_record_stop(struct kwl_server *server, const char *why);
int kwl_record_active(void);
int kwl_record_busy(void);
int kwl_record_wants_frames(void);
void kwl_record_draw(struct kwl_server *server, struct kwl_list *command, VkImage source, VkImageLayout layout);
void kwl_record_frame_done(struct kwl_server *server, unsigned grab, int failed);
void kwl_record_tick(struct kwl_server *server, uint64_t now);
int kwl_record_child_ended(struct kwl_server *server, long child, int status);
void kwl_record_gpu_gone(struct kwl_server *server);
void kwl_record_output_changed(struct kwl_server *server);
void kwl_record_finish(struct kwl_server *server);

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
unsigned kwl_record_panel_open_output(void);
int kwl_record_panel_showing(void);
int kwl_record_panel_box(struct kwl_server *server, struct kwl_overlay_box *box);
void kwl_record_panel_draw(struct kwl_server *server, struct kwl_list *command);
int kwl_record_panel_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_record_panel_motion(struct kwl_server *server);
int kwl_record_panel_key(struct kwl_server *server, uint32_t key, uint32_t state);
void kwl_record_panel_tick(struct kwl_server *server);

#endif

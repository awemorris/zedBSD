/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The screen's recording as the compositor runs it: Shift+Super+R starts
 * /usr/libexec/keiland-recorder, the frames drawn are copied into the slots
 * it gives (record-pictures.c), and the key again, a change of the output or
 * a lost GPU ends it.  The file is the recorder's; the compositor only says
 * how it ended.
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

void kwl_record_toggle(struct kwl_server *server, const char *why);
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

#endif

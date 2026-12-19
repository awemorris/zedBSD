/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A video shown under a window, part of <keiland/keiland.h>.
 */

#ifndef KEILAND_VIDEO_H
#define KEILAND_VIDEO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct kl_window;

/*
 * A video shown under a window (KL_VERSION 119).
 *
 * Where the compositor can put a decoded picture on a plane of the display, a
 * program shows its video there without drawing it: the window's own frame
 * has a hole (a see-through rectangle of premultiplied alpha 0) where the
 * video is, and the picture is shown under it, in a surface of its own, in
 * the window's place.  The compositor tells what it can show
 * (kl_window_video_caps, and KL_WINDOW_VIDEO_CAPS when it changes); a program
 * offers its pictures, and cuts the hole, only while it tells a format.
 *
 * A picture is a decoded image of the GPU that the program owns (a file
 * descriptor of its image with the description the system gave for it): it
 * stays valid until the program is told it is no longer shown, which is the
 * picture's release.  Every picture given to a call of kl_video is released
 * exactly once, with the lock of the video not held: when the compositor
 * gives the picture back, when the same picture is shown again, or when the
 * call that was given it fails.  It is called from the thread that runs the
 * window's events or from the thread of the call.
 */

/* The formats of a video the compositor can show under a window (bits). */
#define KL_VIDEO_NV12	1U

/* What the compositor can do with them (bits): a video shown below the window's own frame. */
#define KL_VIDEO_BELOW	1U

/*
 * What the compositor can show: the formats (KL_VIDEO_*, 0 for none), the
 * flags (KL_VIDEO_*), and the largest picture and the largest place in pixels.
 */
struct kl_video_caps {
	unsigned formats;
	unsigned flags;
	uint32_t max_src_width;
	uint32_t max_src_height;
	uint32_t max_dst_width;
	uint32_t max_dst_height;
};

/*
 * Tells what the compositor can show a window (KL_VERSION 119): the last
 * it told, with KL_WINDOW_VIDEO_CAPS.  It may be called from any thread.
 * Returns 0, EINVAL, or ENOTSUP where the compositor has told nothing (it
 * has no such overlay) and where the system has none.
 */
int kl_window_video_caps(struct kl_window *window, struct kl_video_caps *caps);

/* A window's video: made by kl_video_open, closed by kl_video_close. */
struct kl_video;

/*
 * A picture: its descriptor and the description of its image as the system
 * gave them, the whole image's size, the part of it that is the picture (x,
 * y, width and height, in the image's pixels), a number that tells the
 * images of one decoder from another's (identity) and the picture's
 * place in them (slot), and the call that gives the picture back
 * (release, called with context).
 */
struct kl_video_picture {
	int fd;
	const void *description;
	size_t description_size;
	uint32_t image_width;
	uint32_t image_height;
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	uint64_t identity;
	uint32_t slot;
	void (*release)(void *context);
	void *context;
};

/*
 * Where the video is: whether it is shown, and its place in the window's
 * pixels (the hole of the window's frame), with the part of the picture it
 * shows as shares of the picture's width and height (0 to 1).
 */
struct kl_video_place {
	int shown;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	double src_x;
	double src_y;
	double src_width;
	double src_height;
};

/*
 * Makes the video of a window (the thread that runs the window's events
 * calls it).  Returns 0, or EINVAL, ENOTSUP (the window has none: the
 * compositor shows no overlay, or the window is not on this system's
 * Wayland), ENOMEM.
 */
int kl_video_open(struct kl_window *window, struct kl_video **video);

/*
 * Places the video and shows a picture in it: the picture may be NULL, which
 * keeps the one shown.  The place takes effect with the window's next commit
 * (the video stays in step with the window's frame until kl_video_placed),
 * so a window calls it before the frame whose hole it matches is shown.  A
 * picture is the video's from the call on, also when it fails.  Returns 0,
 * EINVAL (a place or a picture that is none), ENOTSUP (the compositor has
 * never told an NV12 overlay), ENOSPC (too many pictures are in use), or
 * ENOMEM; a picture that was not shown has been given back.
 */
int kl_video_place(struct kl_video *video, const struct kl_video_place *place, const struct kl_video_picture *picture);

/*
 * Tells that the commit of the window's frame has been sent: the video is
 * shown by itself from now on, and kl_video_show shows a picture at once.
 */
void kl_video_placed(struct kl_video *video);

/*
 * Shows a picture in the place of the last kl_video_place, with the same
 * results (a picture is the video's from the call on).
 */
int kl_video_show(struct kl_video *video, const struct kl_video_picture *picture);

/*
 * Makes the video's surface again, which the compositor may have lost track
 * of when it refused a picture (the pictures stay valid).  The place is the
 * next kl_video_place's.  Returns 0, ENOTSUP or ENOMEM.
 */
int kl_video_reset(struct kl_video *video);

/*
 * Closes the video (the thread that runs the window's events calls it,
 * before the window is closed): the pictures not given back are given back.
 */
void kl_video_close(struct kl_video *video);

#ifdef __cplusplus
}
#endif

#endif

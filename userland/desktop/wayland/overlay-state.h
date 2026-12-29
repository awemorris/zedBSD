/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The state of the video overlay plane: which video may take it, when the
 * desktop opens a hole for it, when it goes back to being composed, and how
 * long a video the output refused waits before it is tried again.
 *
 * overlay.c gathers the facts of one pass and hands them to the machine; the
 * machine answers with at most one transition at a time, and overlay.c does
 * what the transition asks of the output.  The machine knows nothing of
 * Wayland or Vulkan, reads no clock (every time is handed to it, in
 * milliseconds), and owns no memory: what it keeps about a surface lives in
 * that surface's struct kwl_overlay_memory.  So the host tests run it alone.
 *
 * The hole (kwl_overlay_machine_hole) is open in ENTERING and PLANE only.
 *
 * Besides the machine, the rules on rectangles alone: how a video's place is
 * cut at the output's edges, whether what is drawn over a video below the
 * desktop leaves it showing, and whether parts cover a rectangle.
 */

#ifndef KWL_OVERLAY_STATE_H
#define KWL_OVERLAY_STATE_H

#include <stdint.h>

/*
 * Where the video stands.  UNAVAILABLE: the output cannot take any video now.
 * COMPOSED: the video is drawn into the desktop.  SETTLING: the conditions
 * hold and the video is watched until it keeps still.  ENTERING: the plane's
 * state went to the output and its answer is awaited.  PLANE: the output took
 * it.  BACKOFF: the output refused it, and it waits to be tried again.
 */
enum kwl_overlay_state {
	KWL_OVERLAY_UNAVAILABLE = 0,
	KWL_OVERLAY_COMPOSED,
	KWL_OVERLAY_SETTLING,
	KWL_OVERLAY_ENTERING,
	KWL_OVERLAY_PLANE,
	KWL_OVERLAY_BACKOFF
};

/*
 * Why a transition was made, or why the video stays composed.
 * KWL_OVERLAY_WHY_NONE means that nothing is wrong.
 */
enum kwl_overlay_why {
	KWL_OVERLAY_WHY_NONE = 0,

	/* Forward steps and waiting. */
	KWL_OVERLAY_WHY_AVAILABLE,
	KWL_OVERLAY_WHY_READY,
	KWL_OVERLAY_WHY_STABLE,
	KWL_OVERLAY_WHY_ACCEPTED,
	KWL_OVERLAY_WHY_RETRY,
	KWL_OVERLAY_WHY_WAITING,

	/* Things drawn over the video, or reading the desktop's picture. */
	KWL_OVERLAY_WHY_POPUP,
	KWL_OVERLAY_WHY_MENU,
	KWL_OVERLAY_WHY_IME,
	KWL_OVERLAY_WHY_CURSOR,
	KWL_OVERLAY_WHY_WINDOW,
	KWL_OVERLAY_WHY_GLASS,
	KWL_OVERLAY_WHY_CAPTURE,
	KWL_OVERLAY_WHY_MIRROR,

	/* The window and the video. */
	KWL_OVERLAY_WHY_ANIMATION,
	KWL_OVERLAY_WHY_NO_CANDIDATE,
	KWL_OVERLAY_WHY_OTHER_VIDEO,
	KWL_OVERLAY_WHY_OTHER_OUTPUT,
	KWL_OVERLAY_WHY_KEY_CHANGED,
	KWL_OVERLAY_WHY_DST_BOUNDS,
	KWL_OVERLAY_WHY_SRC_SCALE,
	KWL_OVERLAY_WHY_FORMAT,
	KWL_OVERLAY_WHY_COLOUR,
	KWL_OVERLAY_WHY_OPAQUE_PARENT,
	KWL_OVERLAY_WHY_SURFACE_GONE,

	/* The output. */
	KWL_OVERLAY_WHY_NO_UNDERLAY,
	KWL_OVERLAY_WHY_ROTATED,
	KWL_OVERLAY_WHY_SCREEN_OFF,
	KWL_OVERLAY_WHY_SLEEP,
	KWL_OVERLAY_WHY_LOCKED,
	KWL_OVERLAY_WHY_SCANOUT,
	KWL_OVERLAY_WHY_LOST,
	KWL_OVERLAY_WHY_OUTPUT_CLOSED,

	/* The driver. */
	KWL_OVERLAY_WHY_IMPORT_FAILED,
	KWL_OVERLAY_WHY_REFUSED
};

/* A rectangle of the plane: a place in the picture or on the output, in physical pixels. */
struct kwl_overlay_box {
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
};

/*
 * One thing drawn over a video of a window that is not on top: a window, or
 * a surface under one, higher in the stack.  box is what it covers, opaque
 * the part of box its picture is opaque over (no width: none), both in the
 * desktop's units.  glass says that it has glass panels, blur that its glass
 * shows what is under it blurred as far as reach carries, centred that it
 * stands over the scene darkened and blurred all over the output,
 * translucent that it is drawn see-through, moving that an animation or a
 * pull moves it.
 */
struct kwl_overlay_cover {
	struct kwl_overlay_box box;
	struct kwl_overlay_box opaque;
	uint32_t reach;
	unsigned glass;
	unsigned blur;
	unsigned centred;
	unsigned translucent;
	unsigned moving;
};

/* The most parts kwl_overlay_covered takes. */
#define KWL_OVERLAY_COVERED_PARTS	8U

/*
 * What, when it changes, makes the video be watched again from the start: the
 * source rectangle before any cut at the screen's edge, the size it is shown
 * at, the picture's format and layout, the side of the desktop and the
 * output's generation.  The place is not part of it.
 */
struct kwl_overlay_key {
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_width;
	uint32_t dst_height;
	uint32_t format;
	uint32_t below;
	uint64_t layout;
	uint64_t output_generation;
};

/*
 * What is remembered about one surface, one per kwl_object and all zero at
 * first.  key is the key of the last time the surface was watched; wait_ms
 * and retry_ms are the refusal's wait (kept while the key is the same);
 * returns_ms, returns, settle_ms and last_return_ms damp a video that goes
 * back and forth; told_why is the last reason said for it.
 */
struct kwl_overlay_memory {
	struct kwl_overlay_key key;
	unsigned key_valid;
	uint32_t wait_ms;
	uint64_t retry_ms;
	uint64_t returns_ms[3];
	unsigned returns;
	uint32_t settle_ms;
	uint64_t last_return_ms;
	enum kwl_overlay_why told_why;
};

/*
 * What one pass found out.  surface and memory are the chosen video's (0 and
 * NULL for none; a video that waits in BACKOFF is given too while it is
 * chosen); unavailable is what keeps every video off the output, blocked what
 * keeps this one off now.
 */
struct kwl_overlay_facts {
	uint64_t now_ms;
	enum kwl_overlay_why unavailable;
	enum kwl_overlay_why blocked;
	struct kwl_overlay_memory *memory;
	uint32_t surface;
	struct kwl_overlay_key key;
	int32_t dst_x;
	int32_t dst_y;
	unsigned fresh;			/* a new picture since the last pass */
	unsigned imported;		/* the picture is imported for the plane */
	unsigned import_failed;
	unsigned answers_pending;	/* a state the output has not answered for yet */
};

/* What the output said about the states given to it. */
enum kwl_overlay_answer {
	KWL_OVERLAY_ANSWER_ACCEPTED = 1,
	KWL_OVERLAY_ANSWER_REFUSED,
	KWL_OVERLAY_ANSWER_LOST
};

/*
 * A transition that was made.  from == to with a why means that the state is
 * the same and only the reason is new.  query_caps asks for the output's
 * capability to be asked again (the refusal's wait reached its limit).
 */
struct kwl_overlay_change {
	unsigned changed;
	enum kwl_overlay_state from;
	enum kwl_overlay_state to;
	enum kwl_overlay_why why;
	uint32_t surface;
	uint32_t retry_ms;
	unsigned query_caps;
};

/*
 * One surface that may be the video: it passed the checks of format, window
 * and overlap.  area is its visible area in physical pixels, updates the new
 * pictures of the last second (0 counts as 1), waiting the answer of
 * kwl_overlay_memory_waiting.
 */
struct kwl_overlay_pick {
	uint32_t surface;
	uint64_t area;
	uint32_t updates;
	unsigned waiting;
};

/*
 * The memory of the choice, one per server and all zero at first: the chosen
 * video, and a larger one that has been larger since rival_since_ms.
 */
struct kwl_overlay_choice {
	uint32_t surface;
	uint32_t rival;
	uint64_t rival_since_ms;
};

/*
 * The one plane: its state, the video it is about (surface and memory, 0 and
 * NULL while nothing is watched), the key and the place watched, the time the
 * state began and the pictures seen since.
 */
struct kwl_overlay_machine {
	enum kwl_overlay_state state;
	uint32_t surface;
	struct kwl_overlay_memory *memory;
	struct kwl_overlay_key key;
	int32_t dst_x;
	int32_t dst_y;
	uint64_t since_ms;
	unsigned pictures;
};

void kwl_overlay_machine_init(struct kwl_overlay_machine *machine);
void kwl_overlay_machine_step(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts, struct kwl_overlay_change *change);
void kwl_overlay_machine_answer(struct kwl_overlay_machine *machine, uint64_t now_ms, enum kwl_overlay_answer answer, struct kwl_overlay_change *change);
void kwl_overlay_machine_forget(struct kwl_overlay_machine *machine, uint32_t surface, uint64_t now_ms, struct kwl_overlay_change *change);
int kwl_overlay_memory_waiting(const struct kwl_overlay_memory *memory, const struct kwl_overlay_key *key, uint64_t now_ms);
uint32_t kwl_overlay_choose(struct kwl_overlay_choice *choice, const struct kwl_overlay_pick *picks, unsigned count, uint64_t now_ms);
int kwl_overlay_machine_hole(const struct kwl_overlay_machine *machine);
const char *kwl_overlay_state_name(enum kwl_overlay_state state);
const char *kwl_overlay_why_name(enum kwl_overlay_why why);
int kwl_overlay_clip(struct kwl_overlay_box *source, struct kwl_overlay_box *destination, uint32_t width, uint32_t height);
int kwl_overlay_covers_clear(const struct kwl_overlay_box *video, unsigned below, const struct kwl_overlay_cover *above, unsigned count);
int kwl_overlay_covered(const struct kwl_overlay_box *area, const struct kwl_overlay_box *parts, unsigned count);

#endif

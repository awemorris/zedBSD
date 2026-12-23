/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The video overlay's state machine and the choice of the video
 * (overlay-state.h; the design is in docs/architecture/graphics-and-wayland.md).
 *
 * The rules, in the order they are looked at:
 *
 *   An output that cannot take any video makes every state UNAVAILABLE; a
 *   usable one makes UNAVAILABLE COMPOSED.
 *   A video that is gone, a condition that fails, or another chosen video
 *   makes the watched states COMPOSED.
 *   On the plane, a lost plane composes, a refusal or an unreadable picture
 *   waits (BACKOFF), and a changed key composes; a move alone keeps it.
 *   A composed video whose conditions hold is watched (SETTLING), or waits
 *   out its refusal (BACKOFF); it takes the plane after it kept still for
 *   OVERLAY_SETTLE_PICTURES pictures and OVERLAY_SETTLE_MS.
 */

#include "overlay-state.h"

#include <stddef.h>
#include <string.h>

/* The pictures and the time a video keeps still before it takes the plane, the time longer while it goes back and forth. */
#define OVERLAY_SETTLE_PICTURES		3U
#define OVERLAY_SETTLE_MS		100U
#define OVERLAY_DAMPED_SETTLE_MS	1000U

/* A video that went back to being composed OVERLAY_RETURNS times within OVERLAY_RETURN_WINDOW_MS is damped. */
#define OVERLAY_RETURNS			3U
#define OVERLAY_RETURN_WINDOW_MS	10000U

/* A refusal's wait: the first, doubled for each next one up to the limit; a plane kept this long forgets it. */
#define OVERLAY_WAIT_FIRST_MS		1000U
#define OVERLAY_WAIT_LIMIT_MS		32000U
#define OVERLAY_WAIT_FORGET_MS		10000U

/* A larger video takes the plane from the chosen one at 3/2 of its weight, kept for this long. */
#define OVERLAY_RIVAL_MS		1000U

static void overlay_change_clear(const struct kwl_overlay_machine *machine, struct kwl_overlay_change *change);
static void overlay_move(struct kwl_overlay_machine *machine, enum kwl_overlay_state to, enum kwl_overlay_why why, struct kwl_overlay_change *change);
static void overlay_plane_settled(struct kwl_overlay_machine *machine, uint64_t now_ms);
static void overlay_compose(struct kwl_overlay_machine *machine, uint64_t now_ms, enum kwl_overlay_why why, struct kwl_overlay_change *change);
static void overlay_count_return(struct kwl_overlay_memory *memory, uint64_t now_ms, enum kwl_overlay_why why);
static void overlay_backoff(struct kwl_overlay_machine *machine, uint64_t now_ms, enum kwl_overlay_why why, struct kwl_overlay_change *change);
static void overlay_unavailable(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts, struct kwl_overlay_change *change);
static void overlay_tell(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts, enum kwl_overlay_why why, struct kwl_overlay_change *change);
static void overlay_watch(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts);
static void overlay_step_composed(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts, struct kwl_overlay_change *change);
static void overlay_step_watched(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts, struct kwl_overlay_change *change);
static void overlay_step_settling(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts, struct kwl_overlay_change *change);
static void overlay_step_shown(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts, struct kwl_overlay_change *change);
static void overlay_step_backoff(struct kwl_overlay_machine *machine, const struct kwl_overlay_facts *facts, struct kwl_overlay_change *change);
static int overlay_key_same(const struct kwl_overlay_key *a, const struct kwl_overlay_key *b);
static uint64_t overlay_pick_weight(const struct kwl_overlay_pick *pick);

/*
 * Starts the machine with no output and no video.
 */
void
kwl_overlay_machine_init(
	struct kwl_overlay_machine *machine)
{
	/* All zero is UNAVAILABLE with nothing watched. */
	memset(machine, 0, sizeof(*machine));
}

/*
 * Makes at most one transition from the facts of a pass.
 *
 * The caller does what the transition asks and calls again while change->changed
 * is set.
 */
void
kwl_overlay_machine_step(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts,
	struct kwl_overlay_change *change)
{
	/* Nothing changed until a rule says so. */
	overlay_change_clear(machine, change);

	/* A plane kept long enough forgets its refusals. */
	overlay_plane_settled(machine, facts->now_ms);

	/* An output that cannot take a video, whatever the state. */
	if (facts->unavailable != KWL_OVERLAY_WHY_NONE) {
		overlay_unavailable(machine, facts, change);
		return;
	}

	/* The output is usable again. */
	if (machine->state == KWL_OVERLAY_UNAVAILABLE) {
		machine->surface = facts->surface;
		overlay_move(machine, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_AVAILABLE, change);
		machine->surface = 0U;
		return;
	}

	/* A composed video waits for its conditions; the other states watch one video. */
	if (machine->state == KWL_OVERLAY_COMPOSED) {
		overlay_step_composed(machine, facts, change);
		return;
	}

	overlay_step_watched(machine, facts, change);
}

/*
 * Takes what the output said about the states given to it.
 *
 * An answer in a state that shows no plane changes nothing.
 */
void
kwl_overlay_machine_answer(
	struct kwl_overlay_machine *machine,
	uint64_t now_ms,
	enum kwl_overlay_answer answer,
	struct kwl_overlay_change *change)
{
	/* Nothing changed until a rule says so. */
	overlay_change_clear(machine, change);
	overlay_plane_settled(machine, now_ms);

	/* Only the states that gave the output a plane have something to hear. */
	if (machine->state != KWL_OVERLAY_ENTERING &&
	    machine->state != KWL_OVERLAY_PLANE)
		return;

	/* The output took the plane off by itself. */
	if (answer == KWL_OVERLAY_ANSWER_LOST) {
		overlay_compose(machine, now_ms, KWL_OVERLAY_WHY_LOST, change);
		return;
	}

	/* The output refused the state: wait, and longer each time. */
	if (answer == KWL_OVERLAY_ANSWER_REFUSED) {
		overlay_backoff(machine, now_ms, KWL_OVERLAY_WHY_REFUSED, change);
		return;
	}

	/* The output took the first shown state. */
	if (machine->state == KWL_OVERLAY_ENTERING) {
		overlay_move(machine, KWL_OVERLAY_PLANE, KWL_OVERLAY_WHY_ACCEPTED, change);
		machine->since_ms = now_ms;
	}
}

/*
 * Lets go of a surface that is going away, before its memory goes.
 */
void
kwl_overlay_machine_forget(
	struct kwl_overlay_machine *machine,
	uint32_t surface,
	uint64_t now_ms,
	struct kwl_overlay_change *change)
{
	/* Nothing changed unless the machine watches this surface. */
	overlay_change_clear(machine, change);
	if (surface == 0U)
		return;
	if (machine->surface != surface)
		return;

	/* The memory goes with the surface: it is not touched again. */
	machine->memory = NULL;

	/* The watched states go back to being composed. */
	if (machine->state != KWL_OVERLAY_UNAVAILABLE &&
	    machine->state != KWL_OVERLAY_COMPOSED) {
		overlay_move(machine, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_SURFACE_GONE, change);
		machine->since_ms = now_ms;
	}

	/* Nothing is watched. */
	machine->surface = 0U;
}

/*
 * Tells whether a surface still waits out a refusal for this key: the same key
 * as the one refused, before its deadline.
 */
int
kwl_overlay_memory_waiting(
	const struct kwl_overlay_memory *memory,
	const struct kwl_overlay_key *key,
	uint64_t now_ms)
{
	int same;

	/* A surface that was never refused, or whose deadline passed. */
	if (memory->wait_ms == 0U)
		return 0;
	if (now_ms >= memory->retry_ms)
		return 0;

	/* A refusal of another key does not hold this one. */
	if (!memory->key_valid)
		return 0;
	same = overlay_key_same(&memory->key, key);
	if (!same)
		return 0;

	/* Succeeded: it waits. */
	return 1;
}

/*
 * Chooses the video among the surfaces that may be it.
 *
 * The videos that wait out a refusal are left aside while one does not.  The
 * chosen video is kept until another has 3/2 of its weight for
 * OVERLAY_RIVAL_MS.  Returns the chosen surface, 0 when there is none.
 */
uint32_t
kwl_overlay_choose(
	struct kwl_overlay_choice *choice,
	const struct kwl_overlay_pick *picks,
	unsigned count,
	uint64_t now_ms)
{
	const struct kwl_overlay_pick *current;
	const struct kwl_overlay_pick *largest;
	const struct kwl_overlay_pick *rival;
	uint64_t weight;
	uint64_t current_weight;
	uint64_t largest_weight;
	uint64_t rival_weight;
	unsigned usable;
	unsigned index;

	/* Whether any video does not wait; when all wait, all are compared. */
	usable = 0U;
	for (index = 0U; index < count; index++) {
		if (!picks[index].waiting)
			usable = 1U;
	}

	/* The chosen video and the largest one among those compared (the first of equal weights). */
	current = NULL;
	largest = NULL;
	current_weight = 0U;
	largest_weight = 0U;
	for (index = 0U; index < count; index++) {
		if (usable && picks[index].waiting)
			continue;
		weight = overlay_pick_weight(&picks[index]);
		if (largest == NULL || weight > largest_weight) {
			largest = &picks[index];
			largest_weight = weight;
		}
		if (choice->surface != 0U && picks[index].surface == choice->surface) {
			current = &picks[index];
			current_weight = weight;
		}
	}

	/* No video at all. */
	if (largest == NULL) {
		choice->surface = 0U;
		choice->rival = 0U;
		return 0U;
	}

	/* The chosen video is gone: the largest takes over at once. */
	if (current == NULL) {
		choice->surface = largest->surface;
		choice->rival = 0U;
		return choice->surface;
	}

	/* The largest of the videos with 3/2 of the chosen one's weight. */
	rival = NULL;
	rival_weight = 0U;
	for (index = 0U; index < count; index++) {
		if (usable && picks[index].waiting)
			continue;
		if (&picks[index] == current)
			continue;
		weight = overlay_pick_weight(&picks[index]);
		if (weight * 2U < current_weight * 3U)
			continue;
		if (rival == NULL || weight > rival_weight) {
			rival = &picks[index];
			rival_weight = weight;
		}
	}

	/* None is large enough: the count starts again. */
	if (rival == NULL) {
		choice->rival = 0U;
		return choice->surface;
	}

	/* A new rival is counted from now. */
	if (choice->rival != rival->surface) {
		choice->rival = rival->surface;
		choice->rival_since_ms = now_ms;
		return choice->surface;
	}

	/* The same rival long enough takes the plane. */
	if (now_ms - choice->rival_since_ms >= OVERLAY_RIVAL_MS) {
		choice->surface = rival->surface;
		choice->rival = 0U;
	}

	/* Succeeded: the chosen video. */
	return choice->surface;
}

/*
 * Tells whether the desktop has a hole for the video.
 */
int
kwl_overlay_machine_hole(
	const struct kwl_overlay_machine *machine)
{
	/* The plane's states. */
	if (machine->state == KWL_OVERLAY_ENTERING)
		return 1;
	if (machine->state == KWL_OVERLAY_PLANE)
		return 1;

	/* Succeeded: the video is composed. */
	return 0;
}

/*
 * Names a state for the log.
 */
const char *
kwl_overlay_state_name(
	enum kwl_overlay_state state)
{
	static const char *const names[] = {
		"unavailable", "composed", "settling", "entering", "plane", "backoff"
	};

	/* A value outside the enum is not named. */
	if ((unsigned)state >= sizeof(names) / sizeof(names[0]))
		return "?";

	/* Succeeded: its name. */
	return names[state];
}

/*
 * Names a reason for the log.
 */
const char *
kwl_overlay_why_name(
	enum kwl_overlay_why why)
{
	static const char *const names[] = {
		"none",
		"available", "ready", "stable", "accepted", "retry", "waiting",
		"popup", "menu", "ime", "cursor", "window", "glass", "capture", "mirror",
		"animation", "no-candidate", "other-video", "other-output", "key-changed", "dst-bounds", "src-scale", "format", "colour",
		"opaque-parent", "surface-gone",
		"no-underlay", "rotated", "screen-off", "sleep", "locked", "scanout", "lost", "output-closed",
		"import-failed", "refused"
	};

	/* A value outside the enum is not named. */
	if ((unsigned)why >= sizeof(names) / sizeof(names[0]))
		return "?";

	/* Succeeded: its name. */
	return names[why];
}

/* Starts a change record that says nothing happened. */
static void
overlay_change_clear(
	const struct kwl_overlay_machine *machine,
	struct kwl_overlay_change *change)
{
	/* The state stays and no reason is given. */
	memset(change, 0, sizeof(*change));
	change->from = machine->state;
	change->to = machine->state;
	change->surface = machine->surface;
}

/* Changes the state and records the transition; the surface's memory hears the reason it is composed for. */
static void
overlay_move(
	struct kwl_overlay_machine *machine,
	enum kwl_overlay_state to,
	enum kwl_overlay_why why,
	struct kwl_overlay_change *change)
{
	/* The record the caller acts on. */
	change->changed = 1U;
	change->from = machine->state;
	change->to = to;
	change->why = why;
	change->surface = machine->surface;
	machine->state = to;

	/* A later composed line for the same reason would say it twice. */
	if (machine->memory == NULL)
		return;
	if (to == KWL_OVERLAY_COMPOSED || to == KWL_OVERLAY_UNAVAILABLE) {
		machine->memory->told_why = why;
	} else {
		machine->memory->told_why = KWL_OVERLAY_WHY_NONE;
	}
}

/* Forgets the refusals of a video the plane has kept for OVERLAY_WAIT_FORGET_MS. */
static void
overlay_plane_settled(
	struct kwl_overlay_machine *machine,
	uint64_t now_ms)
{
	/* Only a plane that shows and has a memory. */
	if (machine->state != KWL_OVERLAY_PLANE)
		return;
	if (machine->memory == NULL)
		return;

	/* The next refusal starts from the first wait. */
	if (now_ms - machine->since_ms >= OVERLAY_WAIT_FORGET_MS)
		machine->memory->wait_ms = 0U;
}

/* Sends the watched video back to being composed, counting a return from the plane. */
static void
overlay_compose(
	struct kwl_overlay_machine *machine,
	uint64_t now_ms,
	enum kwl_overlay_why why,
	struct kwl_overlay_change *change)
{
	/* A video that had the plane and lost it is counted. */
	if (machine->state == KWL_OVERLAY_ENTERING ||
	    machine->state == KWL_OVERLAY_PLANE) {
		if (machine->memory != NULL)
			overlay_count_return(machine->memory, now_ms, why);
	}

	/* The transition, then nothing is watched. */
	overlay_move(machine, KWL_OVERLAY_COMPOSED, why, change);
	machine->since_ms = now_ms;
	machine->surface = 0U;
	machine->memory = NULL;
}

/* Counts a return from the plane and damps a video that goes back and forth. */
static void
overlay_count_return(
	struct kwl_overlay_memory *memory,
	uint64_t now_ms,
	enum kwl_overlay_why why)
{
	unsigned index;
	unsigned kept;

	/* What the user or the machine did, not the video: not counted. */
	if (why == KWL_OVERLAY_WHY_SCREEN_OFF ||
	    why == KWL_OVERLAY_WHY_SLEEP ||
	    why == KWL_OVERLAY_WHY_LOCKED ||
	    why == KWL_OVERLAY_WHY_SURFACE_GONE ||
	    why == KWL_OVERLAY_WHY_LOST)
		return;

	/* A video that did not come back for long enough is trusted again before this return counts. */
	if (now_ms - memory->last_return_ms >= OVERLAY_RETURN_WINDOW_MS)
		memory->settle_ms = 0U;

	/* The returns still inside the window, oldest first. */
	kept = 0U;
	for (index = 0U; index < memory->returns; index++) {
		if (now_ms - memory->returns_ms[index] >= OVERLAY_RETURN_WINDOW_MS)
			continue;
		memory->returns_ms[kept] = memory->returns_ms[index];
		kept++;
	}

	/* The oldest makes room when the list is full. */
	if (kept == OVERLAY_RETURNS) {
		memmove(memory->returns_ms, memory->returns_ms + 1, (OVERLAY_RETURNS - 1U) * sizeof(memory->returns_ms[0]));
		kept--;
	}

	/* This return. */
	memory->returns_ms[kept] = now_ms;
	memory->returns = kept + 1U;
	memory->last_return_ms = now_ms;

	/* Enough returns within the window: the video has to keep still longer. */
	if (memory->returns >= OVERLAY_RETURNS)
		memory->settle_ms = OVERLAY_DAMPED_SETTLE_MS;
}

/* Makes the video wait out a refusal, twice as long as the last one up to the limit. */
static void
overlay_backoff(
	struct kwl_overlay_machine *machine,
	uint64_t now_ms,
	enum kwl_overlay_why why,
	struct kwl_overlay_change *change)
{
	struct kwl_overlay_memory *memory;

	/* The wait doubles from the first one; its deadline is from now. */
	memory = machine->memory;
	if (memory->wait_ms == 0U) {
		memory->wait_ms = OVERLAY_WAIT_FIRST_MS;
	} else if (memory->wait_ms >= OVERLAY_WAIT_LIMIT_MS / 2U) {
		memory->wait_ms = OVERLAY_WAIT_LIMIT_MS;
	} else {
		memory->wait_ms *= 2U;
	}
	memory->retry_ms = now_ms + memory->wait_ms;

	/* The transition with its wait. */
	overlay_move(machine, KWL_OVERLAY_BACKOFF, why, change);
	machine->since_ms = now_ms;
	change->retry_ms = memory->wait_ms;

	/* A wait at the limit: the output's capability may have gone. */
	if (memory->wait_ms >= OVERLAY_WAIT_LIMIT_MS)
		change->query_caps = 1U;
}

/* Makes the machine UNAVAILABLE, or says once why the chosen video is composed while it stays so. */
static void
overlay_unavailable(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts,
	struct kwl_overlay_change *change)
{
	/* Already unavailable: only the reason may be new. */
	if (machine->state == KWL_OVERLAY_UNAVAILABLE) {
		overlay_tell(machine, facts, facts->unavailable, change);
		return;
	}

	/* The watched video goes with the state; a return because of the output is not counted. */
	if (machine->state == KWL_OVERLAY_COMPOSED) {
		machine->surface = facts->surface;
		machine->memory = facts->memory;
	}
	overlay_move(machine, KWL_OVERLAY_UNAVAILABLE, facts->unavailable, change);
	machine->since_ms = facts->now_ms;
	machine->surface = 0U;
	machine->memory = NULL;
}

/* Says why a video is not on the plane, once for each new reason of a surface. */
static void
overlay_tell(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts,
	enum kwl_overlay_why why,
	struct kwl_overlay_change *change)
{
	/* No video, or a reason already said for it. */
	if (facts->surface == 0U || facts->memory == NULL)
		return;
	if (facts->memory->told_why == why)
		return;

	/* A change of reason only: the state stays. */
	facts->memory->told_why = why;
	change->changed = 1U;
	change->from = machine->state;
	change->to = machine->state;
	change->why = why;
	change->surface = facts->surface;
}

/* Starts watching the video from the beginning; a new key drops the refusal's wait. */
static void
overlay_watch(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts)
{
	struct kwl_overlay_memory *memory;
	int same;

	/* A wait kept for another key does not apply. */
	memory = facts->memory;
	same = 0;
	if (memory->key_valid)
		same = overlay_key_same(&memory->key, &facts->key);
	if (!same) {
		memory->wait_ms = 0U;
		memory->retry_ms = 0U;
		memory->key = facts->key;
		memory->key_valid = 1U;
	}

	/* A damped video that stayed away long enough is trusted again. */
	if (memory->settle_ms != 0U &&
	    facts->now_ms - memory->last_return_ms >= OVERLAY_RETURN_WINDOW_MS) {
		memory->settle_ms = 0U;
		memory->returns = 0U;
	}

	/* What is watched, and from when. */
	machine->surface = facts->surface;
	machine->memory = memory;
	machine->key = facts->key;
	machine->dst_x = facts->dst_x;
	machine->dst_y = facts->dst_y;
	machine->since_ms = facts->now_ms;
	machine->pictures = 0U;
}

/* A composed video whose conditions hold is watched, or waits out its refusal. */
static void
overlay_step_composed(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts,
	struct kwl_overlay_change *change)
{
	int waiting;

	/* No video: nothing to say. */
	if (facts->surface == 0U || facts->memory == NULL)
		return;

	/* A condition fails: said once. */
	if (facts->blocked != KWL_OVERLAY_WHY_NONE) {
		overlay_tell(machine, facts, facts->blocked, change);
		return;
	}

	/* A refusal of this key still waits. */
	waiting = kwl_overlay_memory_waiting(facts->memory, &facts->key, facts->now_ms);
	if (waiting) {
		machine->surface = facts->surface;
		machine->memory = facts->memory;
		machine->key = facts->key;
		machine->since_ms = facts->now_ms;
		overlay_move(machine, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_WHY_WAITING, change);
		change->retry_ms = (uint32_t)(facts->memory->retry_ms - facts->now_ms);
		return;
	}

	/* Watched from now on. */
	overlay_watch(machine, facts);
	overlay_move(machine, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_READY, change);
}

/* The rules every watched state shares, then the state's own. */
static void
overlay_step_watched(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts,
	struct kwl_overlay_change *change)
{
	/* No video is left. */
	if (facts->surface == 0U || facts->memory == NULL) {
		overlay_compose(machine, facts->now_ms, KWL_OVERLAY_WHY_NO_CANDIDATE, change);
		return;
	}

	/* A condition fails. */
	if (facts->blocked != KWL_OVERLAY_WHY_NONE) {
		overlay_compose(machine, facts->now_ms, facts->blocked, change);
		return;
	}

	/* Another video was chosen. */
	if (facts->surface != machine->surface || facts->memory != machine->memory) {
		overlay_compose(machine, facts->now_ms, KWL_OVERLAY_WHY_OTHER_VIDEO, change);
		return;
	}

	/* The state's own rules. */
	if (machine->state == KWL_OVERLAY_SETTLING) {
		overlay_step_settling(machine, facts, change);
	} else if (machine->state == KWL_OVERLAY_BACKOFF) {
		overlay_step_backoff(machine, facts, change);
	} else {
		overlay_step_shown(machine, facts, change);
	}
}

/* Counts the pictures of a video that keeps still, and gives it the plane once it kept still long enough. */
static void
overlay_step_settling(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts,
	struct kwl_overlay_change *change)
{
	uint32_t settle;
	int same;

	/* A new key or place starts the count again. */
	same = overlay_key_same(&machine->key, &facts->key);
	if (!same ||
	    machine->dst_x != facts->dst_x ||
	    machine->dst_y != facts->dst_y)
		overlay_watch(machine, facts);

	/* A new picture. */
	if (facts->fresh)
		machine->pictures++;

	/* A picture the plane cannot read: wait, as for a refusal. */
	if (facts->import_failed) {
		overlay_backoff(machine, facts->now_ms, KWL_OVERLAY_WHY_IMPORT_FAILED, change);
		return;
	}

	/* Still long enough: the pictures, the time, the earlier answers and the picture ready. */
	settle = OVERLAY_SETTLE_MS;
	if (machine->memory->settle_ms != 0U)
		settle = machine->memory->settle_ms;
	if (machine->pictures < OVERLAY_SETTLE_PICTURES)
		return;
	if (facts->now_ms - machine->since_ms < settle)
		return;
	if (facts->answers_pending)
		return;
	if (!facts->imported)
		return;

	/* The plane's state goes to the output. */
	overlay_move(machine, KWL_OVERLAY_ENTERING, KWL_OVERLAY_WHY_STABLE, change);
	machine->since_ms = facts->now_ms;
}

/* A video on the plane, or going there: an unreadable picture waits, a new key composes, a move follows. */
static void
overlay_step_shown(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts,
	struct kwl_overlay_change *change)
{
	int same;

	/* A picture the plane cannot read is composed from it on. */
	if (facts->import_failed) {
		overlay_backoff(machine, facts->now_ms, KWL_OVERLAY_WHY_IMPORT_FAILED, change);
		return;
	}

	/* A new key is never tried on a frame with a hole: composed, then watched again. */
	same = overlay_key_same(&machine->key, &facts->key);
	if (!same) {
		overlay_compose(machine, facts->now_ms, KWL_OVERLAY_WHY_KEY_CHANGED, change);
		return;
	}

	/* The plane moves with the hole. */
	machine->dst_x = facts->dst_x;
	machine->dst_y = facts->dst_y;
}

/* A refused video waits for its deadline, or for a new key. */
static void
overlay_step_backoff(
	struct kwl_overlay_machine *machine,
	const struct kwl_overlay_facts *facts,
	struct kwl_overlay_change *change)
{
	int same;

	/* A new key may be taken: the wait is dropped. */
	same = overlay_key_same(&machine->memory->key, &facts->key);
	if (!same) {
		overlay_watch(machine, facts);
		overlay_move(machine, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_KEY_CHANGED, change);
		return;
	}

	/* The deadline passed: tried again, keeping the wait to double. */
	if (facts->now_ms >= machine->memory->retry_ms) {
		overlay_watch(machine, facts);
		overlay_move(machine, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_RETRY, change);
	}
}

/* Tells whether two keys are the same. */
static int
overlay_key_same(
	const struct kwl_overlay_key *a,
	const struct kwl_overlay_key *b)
{
	/* The source rectangle. */
	if (a->src_x != b->src_x || a->src_y != b->src_y)
		return 0;
	if (a->src_width != b->src_width || a->src_height != b->src_height)
		return 0;

	/* The size shown and the side of the desktop. */
	if (a->dst_width != b->dst_width || a->dst_height != b->dst_height)
		return 0;
	if (a->below != b->below)
		return 0;

	/* The picture's format and layout, and the output. */
	if (a->format != b->format || a->layout != b->layout)
		return 0;
	if (a->output_generation != b->output_generation)
		return 0;

	/* Succeeded: the same. */
	return 1;
}

/* Weighs a video: its visible area times the new pictures of a second, at least one. */
static uint64_t
overlay_pick_weight(
	const struct kwl_overlay_pick *pick)
{
	uint64_t updates;

	/* A video that shows one picture still weighs its area. */
	updates = pick->updates;
	if (updates == 0U)
		updates = 1U;

	/* Succeeded: the weight. */
	return pick->area * updates;
}

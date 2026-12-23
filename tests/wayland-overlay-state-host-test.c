/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the video overlay's state machine and choice of video
 * (userland/desktop/wayland/overlay-state.c) on a made-up clock.
 *
 * It checks every transition of the state table one by one, and that no other
 * input changes a state (every state against every combination of inputs, the
 * expected state worked out from the table); how long a video keeps still
 * before it takes the plane; the wait after refusals (doubling to 32 s, kept
 * while the key is the same, dropped by a new key or by 10 s on the plane);
 * the damping of a video that goes back and forth; and the choice between two
 * videos, together with the machine.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland tests/wayland-overlay-state-host-test.c -o <out> && <out>
 */

#include "userland/desktop/wayland/overlay-state.c"

#include <stdio.h>
#include <stdlib.h>

/* The transitions one scene records. */
#define LOG_MAX		128U

/*
 * One video and the machine: the surface's memory, the facts of the next pass,
 * and the transitions made so far.
 */
struct scene {
	struct kwl_overlay_machine machine;
	struct kwl_overlay_memory memory;
	struct kwl_overlay_facts facts;
	struct kwl_overlay_change log[LOG_MAX];
	unsigned count;
};

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static struct kwl_overlay_key make_key(uint32_t width, uint32_t height);
static void scene_start(struct scene *scene);
static void record(struct scene *scene, const struct kwl_overlay_change *change);
static void pass_at(struct scene *scene, uint64_t now_ms, unsigned fresh);
static void answer_at(struct scene *scene, uint64_t now_ms, enum kwl_overlay_answer answer);
static void to_settling(struct scene *scene, uint64_t now_ms);
static void to_entering(struct scene *scene, uint64_t now_ms);
static void to_plane(struct scene *scene, uint64_t now_ms);
static int last_is(const struct scene *scene, enum kwl_overlay_state from, enum kwl_overlay_state to, enum kwl_overlay_why why);
static void case_output(void);
static void case_composed(void);
static void case_settling(void);
static void case_shown(void);
static void case_backoff(void);
static void case_exhaustive(void);
static void case_stability(void);
static void case_refusals(void);
static void case_wait_and_key(void);
static void case_damping(void);
static void case_choice(void);
static void case_choice_with_machine(void);
static void case_forget(void);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The state table's rows, then the whole input space, then the rules over time. */
	case_output();
	case_composed();
	case_settling();
	case_shown();
	case_backoff();
	case_exhaustive();
	case_stability();
	case_refusals();
	case_wait_and_key();
	case_damping();
	case_choice();
	case_choice_with_machine();
	case_forget();

	/* The outcome. */
	printf("wayland-overlay-state-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Counts one check and names it when it fails. */
static void
check(
	int condition,
	const char *name)
{
	/* One more check. */
	checks++;
	if (condition)
		return;

	/* A failed one is named. */
	failures++;
	printf("FAIL %s\n", name);
}

/* A key of a 640x360 NV12 picture shown below the desktop at the given size. */
static struct kwl_overlay_key
make_key(
	uint32_t width,
	uint32_t height)
{
	struct kwl_overlay_key key;

	/* Every field is set, so equal keys compare equal. */
	memset(&key, 0, sizeof(key));
	key.src_width = 640U;
	key.src_height = 360U;
	key.dst_width = width;
	key.dst_height = height;
	key.format = 0x3231564eU;
	key.below = 1U;
	key.layout = 1U;
	key.output_generation = 1U;

	/* Succeeded: the key. */
	return key;
}

/* A usable output and one video whose conditions hold, the machine at its start. */
static void
scene_start(
	struct scene *scene)
{
	/* A machine with no history. */
	memset(scene, 0, sizeof(*scene));
	kwl_overlay_machine_init(&scene->machine);

	/* The video. */
	scene->facts.memory = &scene->memory;
	scene->facts.surface = 1U;
	scene->facts.key = make_key(1920U, 1080U);
	scene->facts.imported = 1U;
}

/* Keeps a transition. */
static void
record(
	struct scene *scene,
	const struct kwl_overlay_change *change)
{
	/* Only what changed, while there is room. */
	if (!change->changed)
		return;
	if (scene->count == LOG_MAX)
		return;
	scene->log[scene->count] = *change;
	scene->count++;
}

/* One pass at a time: the machine steps until it settles, as the compositor does. */
static void
pass_at(
	struct scene *scene,
	uint64_t now_ms,
	unsigned fresh)
{
	struct kwl_overlay_change change;
	unsigned step;

	/* The pass's facts. */
	scene->facts.now_ms = now_ms;
	scene->facts.fresh = fresh;

	/* At most four transitions. */
	for (step = 0U; step < 4U; step++) {
		kwl_overlay_machine_step(&scene->machine, &scene->facts, &change);
		record(scene, &change);
		if (!change.changed)
			break;
	}
}

/* The output's answer at a time. */
static void
answer_at(
	struct scene *scene,
	uint64_t now_ms,
	enum kwl_overlay_answer answer)
{
	struct kwl_overlay_change change;

	/* One answer, one transition at most. */
	kwl_overlay_machine_answer(&scene->machine, now_ms, answer, &change);
	record(scene, &change);
}

/* From the start to SETTLING with the first picture at now_ms. */
static void
to_settling(
	struct scene *scene,
	uint64_t now_ms)
{
	/* The output becomes usable and the video is watched. */
	pass_at(scene, now_ms, 1U);
}

/* From the start to ENTERING at now_ms + 100, three pictures 50 ms apart. */
static void
to_entering(
	struct scene *scene,
	uint64_t now_ms)
{
	/* Watched, then still for three pictures and 100 ms. */
	to_settling(scene, now_ms);
	pass_at(scene, now_ms + 50U, 1U);
	pass_at(scene, now_ms + 100U, 1U);
}

/* From the start to PLANE at now_ms + 130. */
static void
to_plane(
	struct scene *scene,
	uint64_t now_ms)
{
	/* The output takes the first shown state. */
	to_entering(scene, now_ms);
	answer_at(scene, now_ms + 130U, KWL_OVERLAY_ANSWER_ACCEPTED);
}

/* Tells whether the last transition was this one. */
static int
last_is(
	const struct scene *scene,
	enum kwl_overlay_state from,
	enum kwl_overlay_state to,
	enum kwl_overlay_why why)
{
	const struct kwl_overlay_change *change;

	/* No transition at all. */
	if (scene->count == 0U)
		return 0;

	/* The newest one. */
	change = &scene->log[scene->count - 1U];
	if (change->from != from || change->to != to)
		return 0;
	if (change->why != why)
		return 0;

	/* Succeeded: it is that one. */
	return 1;
}

/* The rows of the output: unavailable from every state, and usable again. */
static void
case_output(
	void)
{
	struct scene scene;
	enum kwl_overlay_why reasons[7] = {
		KWL_OVERLAY_WHY_OUTPUT_CLOSED, KWL_OVERLAY_WHY_ROTATED, KWL_OVERLAY_WHY_SCREEN_OFF, KWL_OVERLAY_WHY_SLEEP,
		KWL_OVERLAY_WHY_SCANOUT, KWL_OVERLAY_WHY_NO_UNDERLAY, KWL_OVERLAY_WHY_LOST
	};
	unsigned index;

	/* A usable output leaves UNAVAILABLE for COMPOSED, which watches at once. */
	scene_start(&scene);
	pass_at(&scene, 1000U, 1U);
	check(scene.log[0].from == KWL_OVERLAY_UNAVAILABLE && scene.log[0].to == KWL_OVERLAY_COMPOSED, "output usable composes");
	check(scene.log[0].why == KWL_OVERLAY_WHY_AVAILABLE, "output usable says available");

	/* Every reason an output is unavailable, from the plane. */
	for (index = 0U; index < 7U; index++) {
		scene_start(&scene);
		to_plane(&scene, 1000U);
		scene.facts.unavailable = reasons[index];
		pass_at(&scene, 2000U, 0U);
		check(last_is(&scene, KWL_OVERLAY_PLANE, KWL_OVERLAY_UNAVAILABLE, reasons[index]), "plane to unavailable");
		check(!kwl_overlay_machine_hole(&scene.machine), "no hole when unavailable");

		/* The same reason is not said again. */
		pass_at(&scene, 2010U, 1U);
		check(scene.log[scene.count - 1U].to == KWL_OVERLAY_UNAVAILABLE, "stays unavailable");
		check(last_is(&scene, KWL_OVERLAY_PLANE, KWL_OVERLAY_UNAVAILABLE, reasons[index]), "the reason is said once");
	}

	/* A video never on the plane is told the reason once, and the state stays. */
	scene_start(&scene);
	scene.facts.unavailable = KWL_OVERLAY_WHY_NO_UNDERLAY;
	pass_at(&scene, 1000U, 1U);
	pass_at(&scene, 1010U, 1U);
	check(scene.count == 1U, "one line for a video that never gets there");
	check(last_is(&scene, KWL_OVERLAY_UNAVAILABLE, KWL_OVERLAY_UNAVAILABLE, KWL_OVERLAY_WHY_NO_UNDERLAY), "the line names the reason");
}

/* The rows of COMPOSED: watched, waiting, and told why not. */
static void
case_composed(
	void)
{
	struct scene scene;

	/* The conditions met with no wait: watched. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	check(last_is(&scene, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_READY), "composed to settling");

	/* A failing condition: composed, said once for the same reason and again for a new one. */
	scene_start(&scene);
	scene.facts.blocked = KWL_OVERLAY_WHY_GLASS;
	pass_at(&scene, 1000U, 1U);
	pass_at(&scene, 1010U, 1U);
	check(scene.machine.state == KWL_OVERLAY_COMPOSED, "blocked stays composed");
	check(scene.count == 2U, "blocked told once after the output");
	scene.facts.blocked = KWL_OVERLAY_WHY_MENU;
	pass_at(&scene, 1020U, 1U);
	check(last_is(&scene, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_MENU), "a new reason is told");

	/* The same key still waiting: BACKOFF with what is left of the wait. */
	scene_start(&scene);
	scene.memory.key = make_key(1920U, 1080U);
	scene.memory.key_valid = 1U;
	scene.memory.wait_ms = 4000U;
	scene.memory.retry_ms = 4000U;
	pass_at(&scene, 1000U, 1U);
	check(last_is(&scene, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_WHY_WAITING), "composed to backoff");
	check(scene.log[scene.count - 1U].retry_ms == 3000U, "the wait left");
	check(scene.memory.wait_ms == 4000U, "waiting does not extend");

	/* A late refusal or lost notice does nothing while composed. */
	scene_start(&scene);
	scene.facts.blocked = KWL_OVERLAY_WHY_MENU;
	pass_at(&scene, 1000U, 1U);
	answer_at(&scene, 1010U, KWL_OVERLAY_ANSWER_REFUSED);
	answer_at(&scene, 1020U, KWL_OVERLAY_ANSWER_LOST);
	check(scene.machine.state == KWL_OVERLAY_COMPOSED, "late answers leave composed");
	check(scene.memory.wait_ms == 0U, "late refusal makes no wait");
}

/* The rows of SETTLING. */
static void
case_settling(
	void)
{
	struct scene scene;

	/* A new key or place starts the count again. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	pass_at(&scene, 1050U, 1U);
	scene.facts.dst_x = 10;
	pass_at(&scene, 1100U, 1U);
	check(scene.machine.state == KWL_OVERLAY_SETTLING && scene.machine.pictures == 1U, "a move recounts");
	scene.facts.key = make_key(800U, 450U);
	pass_at(&scene, 1150U, 1U);
	check(scene.machine.state == KWL_OVERLAY_SETTLING && scene.machine.pictures == 1U, "a new size recounts");

	/* An unreadable picture waits. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	scene.facts.import_failed = 1U;
	pass_at(&scene, 1050U, 1U);
	check(last_is(&scene, KWL_OVERLAY_SETTLING, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_WHY_IMPORT_FAILED), "import fails");
	check(scene.memory.wait_ms == 1000U, "import failure waits a second");

	/* Still with the earlier answers in: entering; not while one is pending. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	scene.facts.answers_pending = 1U;
	pass_at(&scene, 1050U, 1U);
	pass_at(&scene, 1100U, 1U);
	pass_at(&scene, 1150U, 1U);
	check(scene.machine.state == KWL_OVERLAY_SETTLING, "a pending answer holds it");
	scene.facts.answers_pending = 0U;
	pass_at(&scene, 1160U, 0U);
	check(last_is(&scene, KWL_OVERLAY_SETTLING, KWL_OVERLAY_ENTERING, KWL_OVERLAY_WHY_STABLE), "then it enters");
	check(kwl_overlay_machine_hole(&scene.machine), "entering has a hole");

	/* The video goes, a condition fails, or another is chosen. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	scene.facts.surface = 0U;
	scene.facts.memory = NULL;
	pass_at(&scene, 1010U, 0U);
	check(last_is(&scene, KWL_OVERLAY_SETTLING, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_NO_CANDIDATE), "no candidate");

	scene_start(&scene);
	to_settling(&scene, 1000U);
	scene.facts.blocked = KWL_OVERLAY_WHY_LOCKED;
	pass_at(&scene, 1010U, 0U);
	check(last_is(&scene, KWL_OVERLAY_SETTLING, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_LOCKED), "lock composes");

	scene_start(&scene);
	to_settling(&scene, 1000U);
	{
		struct kwl_overlay_memory other;

		memset(&other, 0, sizeof(other));
		scene.facts.surface = 2U;
		scene.facts.memory = &other;
		pass_at(&scene, 1010U, 0U);
		check(scene.log[scene.count - 2U].why == KWL_OVERLAY_WHY_OTHER_VIDEO, "other video composes");
		check(scene.log[scene.count - 2U].surface == 1U, "named for the video that had it");
		check(last_is(&scene, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_READY), "and the other is watched");
	}

	/* Late answers leave the count alone. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	answer_at(&scene, 1010U, KWL_OVERLAY_ANSWER_REFUSED);
	answer_at(&scene, 1020U, KWL_OVERLAY_ANSWER_ACCEPTED);
	check(scene.machine.state == KWL_OVERLAY_SETTLING && scene.machine.since_ms == 1000U, "late answers leave settling");
}

/* The rows of ENTERING and PLANE. */
static void
case_shown(
	void)
{
	struct scene scene;

	/* The output takes it. */
	scene_start(&scene);
	to_plane(&scene, 1000U);
	check(last_is(&scene, KWL_OVERLAY_ENTERING, KWL_OVERLAY_PLANE, KWL_OVERLAY_WHY_ACCEPTED), "entering to plane");
	check(kwl_overlay_machine_hole(&scene.machine), "plane has a hole");

	/* The driver took the plane off. */
	answer_at(&scene, 1200U, KWL_OVERLAY_ANSWER_LOST);
	check(last_is(&scene, KWL_OVERLAY_PLANE, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_LOST), "plane lost");
	check(scene.memory.returns == 0U, "lost is not counted");

	/* A refusal from ENTERING and from PLANE. */
	scene_start(&scene);
	to_entering(&scene, 1000U);
	answer_at(&scene, 1110U, KWL_OVERLAY_ANSWER_REFUSED);
	check(last_is(&scene, KWL_OVERLAY_ENTERING, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_WHY_REFUSED), "entering refused");
	check(scene.log[scene.count - 1U].retry_ms == 1000U, "a second's wait");

	scene_start(&scene);
	to_plane(&scene, 1000U);
	answer_at(&scene, 1200U, KWL_OVERLAY_ANSWER_REFUSED);
	check(last_is(&scene, KWL_OVERLAY_PLANE, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_WHY_REFUSED), "plane refused");
	check(!kwl_overlay_machine_hole(&scene.machine), "no hole in backoff");

	/* An unreadable picture on the plane. */
	scene_start(&scene);
	to_plane(&scene, 1000U);
	scene.facts.import_failed = 1U;
	pass_at(&scene, 1200U, 1U);
	check(last_is(&scene, KWL_OVERLAY_PLANE, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_WHY_IMPORT_FAILED), "plane import fails");

	/* A new key composes; a move does not. */
	scene_start(&scene);
	to_plane(&scene, 1000U);
	scene.facts.dst_x = 30;
	scene.facts.dst_y = 40;
	pass_at(&scene, 1200U, 1U);
	check(scene.machine.state == KWL_OVERLAY_PLANE && scene.machine.dst_x == 30 && scene.machine.dst_y == 40, "a move follows");
	scene.facts.key = make_key(1280U, 720U);
	pass_at(&scene, 1210U, 1U);
	check(scene.log[scene.count - 2U].from == KWL_OVERLAY_PLANE && scene.log[scene.count - 2U].why == KWL_OVERLAY_WHY_KEY_CHANGED, "a new size composes");
	check(last_is(&scene, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_READY), "and is watched again");

	/* A condition, another video, or none. */
	scene_start(&scene);
	to_plane(&scene, 1000U);
	scene.facts.blocked = KWL_OVERLAY_WHY_CAPTURE;
	pass_at(&scene, 1200U, 0U);
	check(last_is(&scene, KWL_OVERLAY_PLANE, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_CAPTURE), "capture composes");

	scene_start(&scene);
	to_entering(&scene, 1000U);
	scene.facts.surface = 0U;
	scene.facts.memory = NULL;
	pass_at(&scene, 1110U, 0U);
	check(last_is(&scene, KWL_OVERLAY_ENTERING, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_NO_CANDIDATE), "no candidate composes");
}

/* The rows of BACKOFF. */
static void
case_backoff(
	void)
{
	struct scene scene;

	/* Before the deadline it stays; a new picture or a move changes nothing. */
	scene_start(&scene);
	to_entering(&scene, 1000U);
	answer_at(&scene, 1110U, KWL_OVERLAY_ANSWER_REFUSED);
	scene.facts.dst_x = 50;
	pass_at(&scene, 2000U, 1U);
	check(scene.machine.state == KWL_OVERLAY_BACKOFF, "waits before the deadline");

	/* A late refusal does not extend the wait. */
	answer_at(&scene, 2050U, KWL_OVERLAY_ANSWER_REFUSED);
	check(scene.memory.wait_ms == 1000U && scene.memory.retry_ms == 2110U, "a late refusal does not extend");

	/* The deadline: tried again. */
	pass_at(&scene, 2110U, 1U);
	check(last_is(&scene, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_RETRY), "retry at the deadline");

	/* A new key, or a new output, drops the wait. */
	scene_start(&scene);
	to_entering(&scene, 1000U);
	answer_at(&scene, 1110U, KWL_OVERLAY_ANSWER_REFUSED);
	scene.facts.key.output_generation = 2U;
	pass_at(&scene, 1200U, 1U);
	check(last_is(&scene, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_KEY_CHANGED), "a new output tries at once");
	check(scene.memory.wait_ms == 0U, "the wait is dropped");

	/* A condition composes, keeping the wait. */
	scene_start(&scene);
	to_entering(&scene, 1000U);
	answer_at(&scene, 1110U, KWL_OVERLAY_ANSWER_REFUSED);
	scene.facts.blocked = KWL_OVERLAY_WHY_POPUP;
	pass_at(&scene, 1200U, 0U);
	check(last_is(&scene, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_WHY_POPUP), "a popup composes");
	scene.facts.blocked = KWL_OVERLAY_WHY_NONE;
	pass_at(&scene, 1300U, 0U);
	check(last_is(&scene, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_BACKOFF, KWL_OVERLAY_WHY_WAITING), "and back to waiting");
}

/* The inputs of the exhaustive case. */
struct inputs {
	unsigned unavailable;
	unsigned blocked;
	unsigned video;		/* 0 the same, 1 none, 2 another */
	unsigned key;
	unsigned move;
	unsigned fresh;
	unsigned imported;
	unsigned failed;
	unsigned pending;
	unsigned waiting;	/* composed only: a wait left for the same key */
	unsigned later;		/* 0 just after, 1 200 ms after, 2 past every wait */
};

/* The state the table says one step leads to. */
static enum kwl_overlay_state
expected_state(
	enum kwl_overlay_state state,
	const struct inputs *inputs)
{
	unsigned pictures;

	/* The output's rows come first. */
	if (inputs->unavailable)
		return KWL_OVERLAY_UNAVAILABLE;
	if (state == KWL_OVERLAY_UNAVAILABLE)
		return KWL_OVERLAY_COMPOSED;

	/* Composed: watched, or waiting. */
	if (state == KWL_OVERLAY_COMPOSED) {
		if (inputs->video == 1U || inputs->blocked)
			return KWL_OVERLAY_COMPOSED;
		if (inputs->video == 0U && inputs->waiting && !inputs->key)
			return KWL_OVERLAY_BACKOFF;
		return KWL_OVERLAY_SETTLING;
	}

	/* The rows every watched state shares. */
	if (inputs->video != 0U || inputs->blocked)
		return KWL_OVERLAY_COMPOSED;

	/* Settling: two pictures seen since 1000, a new key or place starts the count again. */
	if (state == KWL_OVERLAY_SETTLING) {
		if (inputs->failed)
			return KWL_OVERLAY_BACKOFF;
		if (inputs->key || inputs->move)
			return KWL_OVERLAY_SETTLING;
		pictures = 2U + inputs->fresh;
		if (pictures >= 3U && inputs->later >= 1U && !inputs->pending && inputs->imported)
			return KWL_OVERLAY_ENTERING;
		return KWL_OVERLAY_SETTLING;
	}

	/* Backoff: a new key or the deadline tries again. */
	if (state == KWL_OVERLAY_BACKOFF) {
		if (inputs->key || inputs->later == 2U)
			return KWL_OVERLAY_SETTLING;
		return KWL_OVERLAY_BACKOFF;
	}

	/* On the plane, or going there. */
	if (inputs->failed)
		return KWL_OVERLAY_BACKOFF;
	if (inputs->key)
		return KWL_OVERLAY_COMPOSED;
	return state;
}

/* Puts a scene into a state at time 1000 to 1110, ready for one step. */
static uint64_t
prepare(
	struct scene *scene,
	enum kwl_overlay_state state)
{
	/* The start is UNAVAILABLE. */
	scene_start(scene);
	if (state == KWL_OVERLAY_UNAVAILABLE)
		return 1000U;

	/* Composed, held there by a condition that goes away for the step. */
	if (state == KWL_OVERLAY_COMPOSED) {
		scene->facts.blocked = KWL_OVERLAY_WHY_MENU;
		pass_at(scene, 1000U, 1U);
		scene->facts.blocked = KWL_OVERLAY_WHY_NONE;
		return 1000U;
	}

	/* Settling with two pictures since 1000. */
	if (state == KWL_OVERLAY_SETTLING) {
		to_settling(scene, 1000U);
		pass_at(scene, 1050U, 1U);
		return 1000U;
	}

	/* On the way to the plane, on it, or refused at 1110. */
	if (state == KWL_OVERLAY_ENTERING) {
		to_entering(scene, 1000U);
		return 1100U;
	}
	if (state == KWL_OVERLAY_PLANE) {
		to_plane(scene, 1000U);
		return 1130U;
	}
	to_entering(scene, 1000U);
	answer_at(scene, 1110U, KWL_OVERLAY_ANSWER_REFUSED);
	return 1110U;
}

/* Every state against every combination of inputs, and every answer. */
static void
case_exhaustive(
	void)
{
	static const uint64_t later_ms[3] = { 10U, 200U, 40000U };
	struct scene scene;
	struct inputs inputs;
	struct kwl_overlay_change change;
	struct kwl_overlay_memory other;
	enum kwl_overlay_state state;
	enum kwl_overlay_state expected;
	unsigned code;
	unsigned rest;
	unsigned wrong;
	unsigned answer;
	uint64_t at;

	/* 3 * 2^8 * 3 combinations of the inputs, for each of the six states. */
	wrong = 0U;
	for (state = KWL_OVERLAY_UNAVAILABLE; state <= KWL_OVERLAY_BACKOFF; state++) {
		for (code = 0U; code < 3U * 3U * 512U; code++) {
			rest = code;
			inputs.video = rest % 3U;
			rest /= 3U;
			inputs.later = rest % 3U;
			rest /= 3U;
			inputs.unavailable = rest & 1U;
			inputs.blocked = (rest >> 1) & 1U;
			inputs.key = (rest >> 2) & 1U;
			inputs.move = (rest >> 3) & 1U;
			inputs.fresh = (rest >> 4) & 1U;
			inputs.imported = (rest >> 5) & 1U;
			inputs.failed = (rest >> 6) & 1U;
			inputs.pending = (rest >> 7) & 1U;
			inputs.waiting = (rest >> 8) & 1U;

			/* The state, then the step's facts. */
			at = prepare(&scene, state);
			at += later_ms[inputs.later];
			memset(&other, 0, sizeof(other));
			scene.facts.now_ms = at;
			scene.facts.unavailable = KWL_OVERLAY_WHY_NONE;
			if (inputs.unavailable)
				scene.facts.unavailable = KWL_OVERLAY_WHY_SLEEP;
			scene.facts.blocked = KWL_OVERLAY_WHY_NONE;
			if (inputs.blocked)
				scene.facts.blocked = KWL_OVERLAY_WHY_MENU;
			if (inputs.video == 1U) {
				scene.facts.surface = 0U;
				scene.facts.memory = NULL;
			} else if (inputs.video == 2U) {
				scene.facts.surface = 2U;
				scene.facts.memory = &other;
			}
			if (inputs.key)
				scene.facts.key = make_key(800U, 450U);
			scene.facts.dst_x = (int32_t)inputs.move * 7;
			scene.facts.fresh = inputs.fresh;
			scene.facts.imported = inputs.imported;
			scene.facts.import_failed = inputs.failed;
			scene.facts.answers_pending = inputs.pending;
			if (state == KWL_OVERLAY_COMPOSED && inputs.waiting) {
				scene.memory.key = make_key(1920U, 1080U);
				scene.memory.key_valid = 1U;
				scene.memory.wait_ms = 1000U;
				scene.memory.retry_ms = at + 500U;
			}

			/* One step, compared with the table. */
			expected = expected_state(state, &inputs);
			kwl_overlay_machine_step(&scene.machine, &scene.facts, &change);
			checks++;
			if (scene.machine.state != expected ||
			    (scene.machine.state != state && (!change.changed || change.to != scene.machine.state))) {
				wrong++;
				if (wrong <= 8U) {
					printf("FAIL exhaustive state=%s code=%u got=%s want=%s\n", kwl_overlay_state_name(state), code,
					    kwl_overlay_state_name(scene.machine.state), kwl_overlay_state_name(expected));
				}
			}
		}

		/* The answers: only ENTERING and PLANE hear them. */
		for (answer = KWL_OVERLAY_ANSWER_ACCEPTED; answer <= KWL_OVERLAY_ANSWER_LOST; answer++) {
			at = prepare(&scene, state);
			expected = state;
			if (state == KWL_OVERLAY_ENTERING || state == KWL_OVERLAY_PLANE) {
				if (answer == KWL_OVERLAY_ANSWER_REFUSED)
					expected = KWL_OVERLAY_BACKOFF;
				if (answer == KWL_OVERLAY_ANSWER_LOST)
					expected = KWL_OVERLAY_COMPOSED;
				if (answer == KWL_OVERLAY_ANSWER_ACCEPTED)
					expected = KWL_OVERLAY_PLANE;
			}
			kwl_overlay_machine_answer(&scene.machine, at + 5U, (enum kwl_overlay_answer)answer, &change);
			check(scene.machine.state == expected, "answer by state");
		}
	}
	if (wrong != 0U) {
		failures++;
		printf("FAIL exhaustive: %u combinations differ\n", wrong);
	}
}

/* Three pictures and 100 ms of the same key and place. */
static void
case_stability(
	void)
{
	struct scene scene;
	unsigned index;

	/* Two pictures at 100 ms: not yet. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	pass_at(&scene, 1100U, 1U);
	check(scene.machine.state == KWL_OVERLAY_SETTLING, "two pictures are not enough");

	/* Three pictures at 99 ms: not yet; at 100 ms: yes. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	pass_at(&scene, 1040U, 1U);
	pass_at(&scene, 1099U, 1U);
	check(scene.machine.state == KWL_OVERLAY_SETTLING, "99 ms are not enough");
	pass_at(&scene, 1100U, 0U);
	check(scene.machine.state == KWL_OVERLAY_ENTERING, "100 ms and three pictures enter");

	/* A place that changes every picture never enters. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	for (index = 1U; index < 50U; index++) {
		scene.facts.dst_y = (int32_t)index;
		pass_at(&scene, 1000U + index * 33U, 1U);
	}
	check(scene.machine.state == KWL_OVERLAY_SETTLING, "a scrolling video stays composed");
}

/* Refusals that go on: the wait doubles to 32 s and the output is asked again. */
static void
case_refusals(
	void)
{
	struct scene scene;
	struct kwl_overlay_change change;
	uint64_t now;
	uint64_t entered[32];
	uint32_t waits[32];
	unsigned count;
	unsigned within;
	unsigned queries;
	unsigned index;

	/* A picture every 33 ms for five minutes; every entering is refused at the next pass. */
	scene_start(&scene);
	count = 0U;
	queries = 0U;
	for (now = 1000U; now < 301000U; now += 33U) {
		pass_at(&scene, now, 1U);
		if (scene.machine.state != KWL_OVERLAY_ENTERING)
			continue;
		kwl_overlay_machine_answer(&scene.machine, now, KWL_OVERLAY_ANSWER_REFUSED, &change);
		if (change.query_caps)
			queries++;
		if (count < 32U) {
			entered[count] = now;
			waits[count] = change.retry_ms;
			count++;
		}
	}

	/* The waits: 1, 2, 4, 8, 16, 32, 32 s. */
	check(count >= 8U, "it keeps trying");
	check(waits[0] == 1000U && waits[1] == 2000U && waits[2] == 4000U && waits[3] == 8000U, "waits double");
	check(waits[4] == 16000U && waits[5] == 32000U && waits[6] == 32000U, "waits stop at 32 s");
	check(queries >= 1U, "the output is asked again");

	/* At most seven entries in the first 63 s, then one every 32 s or so. */
	within = 0U;
	for (index = 0U; index < count; index++) {
		if (entered[index] < entered[0] + 63000U)
			within++;
	}
	check(within <= 7U, "seven tries in the first minute");
	for (index = 7U; index < count; index++)
		check(entered[index] - entered[index - 1U] >= 32000U, "then one every 32 s");
}

/* The wait is the key's: it survives being composed, a new key drops it, 10 s on the plane drop it. */
static void
case_wait_and_key(
	void)
{
	struct scene scene;

	/* A surface with an 8 s wait that is on the plane: a new size, composed, watched, refused: 1 s again. */
	scene_start(&scene);
	to_plane(&scene, 1000U);
	scene.memory.wait_ms = 8000U;
	scene.facts.key = make_key(1280U, 720U);
	pass_at(&scene, 1200U, 1U);
	pass_at(&scene, 1250U, 1U);
	pass_at(&scene, 1300U, 1U);
	check(scene.machine.state == KWL_OVERLAY_ENTERING, "enters with the new size");
	answer_at(&scene, 1310U, KWL_OVERLAY_ANSWER_REFUSED);
	check(scene.log[scene.count - 1U].retry_ms == 1000U, "the new size starts at a second");

	/* A new key while composed, before the deadline: watched at once. */
	scene_start(&scene);
	scene.memory.key = make_key(1920U, 1080U);
	scene.memory.key_valid = 1U;
	scene.memory.wait_ms = 16000U;
	scene.memory.retry_ms = 90000U;
	scene.facts.key = make_key(640U, 360U);
	pass_at(&scene, 1000U, 1U);
	check(last_is(&scene, KWL_OVERLAY_COMPOSED, KWL_OVERLAY_SETTLING, KWL_OVERLAY_WHY_READY), "a new key is tried before the deadline");
	check(scene.memory.wait_ms == 0U, "its wait is gone");

	/* A new key while settling drops it. */
	scene_start(&scene);
	to_settling(&scene, 1000U);
	scene.memory.wait_ms = 8000U;
	scene.facts.key = make_key(640U, 360U);
	pass_at(&scene, 1050U, 1U);
	check(scene.memory.wait_ms == 0U, "settling with a new key drops the wait");

	/* 9.9 s on the plane keeps the wait, 10 s drop it. */
	scene_start(&scene);
	to_plane(&scene, 1000U);
	scene.memory.wait_ms = 4000U;
	pass_at(&scene, 1130U + 9900U, 1U);
	check(scene.memory.wait_ms == 4000U, "9.9 s keep the wait");
	pass_at(&scene, 1130U + 10000U, 1U);
	check(scene.memory.wait_ms == 0U, "10 s drop the wait");

	/* Also when the plane ends without a pass in between. */
	scene_start(&scene);
	to_plane(&scene, 1000U);
	scene.memory.wait_ms = 4000U;
	answer_at(&scene, 20000U, KWL_OVERLAY_ANSWER_REFUSED);
	check(scene.log[scene.count - 1U].retry_ms == 1000U, "a long stay forgets the wait");
}

/* Three returns within 10 s make the video keep still a second; 10 quiet seconds trust it again. */
static void
case_damping(
	void)
{
	struct scene scene;
	uint64_t now;
	unsigned round;

	/* Three times on the plane and back because of a menu. */
	scene_start(&scene);
	now = 1000U;
	for (round = 0U; round < 3U; round++) {
		scene.facts.blocked = KWL_OVERLAY_WHY_NONE;
		pass_at(&scene, now, 1U);
		pass_at(&scene, now + 50U, 1U);
		pass_at(&scene, now + 100U, 1U);
		answer_at(&scene, now + 110U, KWL_OVERLAY_ANSWER_ACCEPTED);
		scene.facts.blocked = KWL_OVERLAY_WHY_MENU;
		pass_at(&scene, now + 200U, 0U);
		now += 1000U;
	}
	check(scene.memory.settle_ms == 1000U, "three returns damp it");

	/* A damped video needs a second. */
	scene.facts.blocked = KWL_OVERLAY_WHY_NONE;
	pass_at(&scene, now, 1U);
	pass_at(&scene, now + 500U, 1U);
	pass_at(&scene, now + 999U, 1U);
	check(scene.machine.state == KWL_OVERLAY_SETTLING, "not after 999 ms");
	pass_at(&scene, now + 1000U, 1U);
	check(scene.machine.state == KWL_OVERLAY_ENTERING, "after a second");

	/* Ten quiet seconds: trusted again at 100 ms. */
	answer_at(&scene, now + 1010U, KWL_OVERLAY_ANSWER_ACCEPTED);
	scene.facts.key = make_key(1280U, 720U);
	now += 20000U;
	pass_at(&scene, now, 1U);
	pass_at(&scene, now + 50U, 1U);
	pass_at(&scene, now + 100U, 1U);
	check(scene.machine.state == KWL_OVERLAY_ENTERING, "100 ms after ten quiet seconds");

	/* What the user or the machine did is not counted. */
	scene_start(&scene);
	now = 1000U;
	for (round = 0U; round < 5U; round++) {
		scene.facts.blocked = KWL_OVERLAY_WHY_NONE;
		scene.facts.unavailable = KWL_OVERLAY_WHY_NONE;
		pass_at(&scene, now, 1U);
		pass_at(&scene, now + 50U, 1U);
		pass_at(&scene, now + 100U, 1U);
		if ((round & 1U) == 0U) {
			scene.facts.blocked = KWL_OVERLAY_WHY_LOCKED;
		} else {
			scene.facts.unavailable = KWL_OVERLAY_WHY_SCREEN_OFF;
		}
		pass_at(&scene, now + 200U, 0U);
		now += 1000U;
	}
	check(scene.memory.settle_ms == 0U && scene.memory.returns == 0U, "lock and screen off are not counted");

	/* Three returns spread over more than 10 s do not damp. */
	scene_start(&scene);
	now = 1000U;
	for (round = 0U; round < 3U; round++) {
		scene.facts.blocked = KWL_OVERLAY_WHY_NONE;
		pass_at(&scene, now, 1U);
		pass_at(&scene, now + 50U, 1U);
		pass_at(&scene, now + 100U, 1U);
		scene.facts.blocked = KWL_OVERLAY_WHY_MENU;
		pass_at(&scene, now + 200U, 0U);
		now += 6000U;
	}
	check(scene.memory.settle_ms == 0U, "slow returns do not damp");
}

/* The choice between videos by area and updates. */
static void
case_choice(
	void)
{
	struct kwl_overlay_choice choice;
	struct kwl_overlay_pick picks[3];

	/* One video is chosen; none is 0. */
	memset(&choice, 0, sizeof(choice));
	memset(picks, 0, sizeof(picks));
	check(kwl_overlay_choose(&choice, picks, 0U, 1000U) == 0U, "no video");
	picks[0].surface = 1U;
	picks[0].area = 1000U;
	picks[0].updates = 30U;
	check(kwl_overlay_choose(&choice, picks, 1U, 1000U) == 1U, "one video");

	/* 1.4 times does not take over. */
	picks[1].surface = 2U;
	picks[1].area = 1400U;
	picks[1].updates = 30U;
	check(kwl_overlay_choose(&choice, picks, 2U, 1100U) == 1U, "1.4 times at once");
	check(kwl_overlay_choose(&choice, picks, 2U, 9000U) == 1U, "1.4 times for ever");

	/* 1.5 times for 0.9 s does not, for 1 s does. */
	picks[1].area = 1500U;
	check(kwl_overlay_choose(&choice, picks, 2U, 10000U) == 1U, "1.5 times first seen");
	check(kwl_overlay_choose(&choice, picks, 2U, 10900U) == 1U, "1.5 times for 0.9 s");
	check(kwl_overlay_choose(&choice, picks, 2U, 11000U) == 2U, "1.5 times for a second");

	/* A change of rival starts the count again. */
	memset(&choice, 0, sizeof(choice));
	check(kwl_overlay_choose(&choice, picks, 1U, 0U) == 1U, "start on the first");
	check(kwl_overlay_choose(&choice, picks, 2U, 100U) == 1U, "rival two");
	picks[2].surface = 3U;
	picks[2].area = 1600U;
	picks[2].updates = 30U;
	check(kwl_overlay_choose(&choice, picks, 3U, 800U) == 1U, "rival three");
	check(kwl_overlay_choose(&choice, picks, 3U, 1200U) == 1U, "three not yet a second");
	check(kwl_overlay_choose(&choice, picks, 3U, 1800U) == 3U, "three after a second");

	/* Zero updates weigh as one. */
	memset(&choice, 0, sizeof(choice));
	picks[0].updates = 0U;
	picks[0].area = 100U;
	picks[1].updates = 0U;
	picks[1].area = 90U;
	check(kwl_overlay_choose(&choice, picks, 2U, 0U) == 1U, "area decides paused videos");

	/* A waiting video is left aside while another does not wait; both waiting compare. */
	memset(&choice, 0, sizeof(choice));
	picks[0].area = 2000U;
	picks[0].updates = 30U;
	picks[1].area = 1000U;
	picks[1].updates = 30U;
	check(kwl_overlay_choose(&choice, picks, 2U, 0U) == 1U, "the larger");
	picks[0].waiting = 1U;
	check(kwl_overlay_choose(&choice, picks, 2U, 10U) == 2U, "the smaller at once while the larger waits");
	picks[0].waiting = 0U;
	check(kwl_overlay_choose(&choice, picks, 2U, 20U) == 2U, "back by the rule");
	check(kwl_overlay_choose(&choice, picks, 2U, 1020U) == 1U, "back after a second");
	picks[0].waiting = 1U;
	picks[1].waiting = 1U;
	check(kwl_overlay_choose(&choice, picks, 2U, 1030U) == 1U, "both waiting: the larger stays");
}

/* The choice and the machine together: one refused video stays and retries, two take turns. */
static void
case_choice_with_machine(
	void)
{
	struct scene scene;
	struct kwl_overlay_memory small;
	struct kwl_overlay_choice choice;
	struct kwl_overlay_pick picks[2];
	uint64_t now;
	uint32_t chosen;
	unsigned count;
	unsigned other;
	unsigned index;
	unsigned retries;

	/* One video that is always refused: kept, waits, retries, never composed for lack of a candidate. */
	scene_start(&scene);
	memset(&choice, 0, sizeof(choice));
	retries = 0U;
	for (now = 1000U; now < 40000U; now += 33U) {
		picks[0].surface = 1U;
		picks[0].area = 2000000U;
		picks[0].updates = 30U;
		picks[0].waiting = (unsigned)kwl_overlay_memory_waiting(&scene.memory, &scene.facts.key, now);
		chosen = kwl_overlay_choose(&choice, picks, 1U, now);
		check(chosen == 1U, "the one video stays chosen");
		pass_at(&scene, now, 1U);
		if (scene.machine.state == KWL_OVERLAY_ENTERING)
			answer_at(&scene, now, KWL_OVERLAY_ANSWER_REFUSED);
	}
	for (index = 0U; index < scene.count; index++) {
		if (scene.log[index].why == KWL_OVERLAY_WHY_RETRY)
			retries++;
		check(scene.log[index].why != KWL_OVERLAY_WHY_NO_CANDIDATE, "no fall to composed");
	}
	check(retries >= 5U, "it is retried");

	/* A larger video always refused and a smaller one accepted: they take turns at each deadline. */
	scene_start(&scene);
	memset(&small, 0, sizeof(small));
	memset(&choice, 0, sizeof(choice));
	count = 0U;
	for (now = 1000U; now < 70000U; now += 33U) {
		picks[0].surface = 1U;
		picks[0].area = 2000000U;
		picks[0].updates = 30U;
		picks[0].waiting = (unsigned)kwl_overlay_memory_waiting(&scene.memory, &scene.facts.key, now);
		picks[1].surface = 2U;
		picks[1].area = 500000U;
		picks[1].updates = 30U;
		picks[1].waiting = 0U;
		chosen = kwl_overlay_choose(&choice, picks, 2U, now);
		if (chosen == 1U) {
			scene.facts.surface = 1U;
			scene.facts.memory = &scene.memory;
		} else {
			scene.facts.surface = 2U;
			scene.facts.memory = &small;
		}
		pass_at(&scene, now, 1U);
		if (scene.machine.state == KWL_OVERLAY_ENTERING) {
			if (scene.machine.surface == 1U) {
				answer_at(&scene, now, KWL_OVERLAY_ANSWER_REFUSED);
				count++;
			} else {
				answer_at(&scene, now, KWL_OVERLAY_ANSWER_ACCEPTED);
			}
		}
	}
	other = 0U;
	for (index = 0U; index < scene.count; index++) {
		if (scene.log[index].why == KWL_OVERLAY_WHY_OTHER_VIDEO)
			other++;
	}
	check(count >= 6U && count <= 8U, "the larger is tried once per deadline");
	check(other >= count, "they take turns");
	check(small.wait_ms == 0U, "the smaller is never refused");
}

/* A surface that goes away: nothing of it is touched again. */
static void
case_forget(
	void)
{
	struct scene scene;
	struct kwl_overlay_memory *memory;
	struct kwl_overlay_change change;

	/* On the plane, then destroyed: composed, and the freed memory is never read (ASan). */
	scene_start(&scene);
	memory = calloc(1U, sizeof(*memory));
	if (memory == NULL) {
		check(0, "calloc");
		return;
	}
	scene.facts.memory = memory;
	to_plane(&scene, 1000U);
	kwl_overlay_machine_forget(&scene.machine, 2U, 1200U, &change);
	check(!change.changed, "another surface is not ours");
	kwl_overlay_machine_forget(&scene.machine, 1U, 1200U, &change);
	free(memory);
	check(change.changed && change.why == KWL_OVERLAY_WHY_SURFACE_GONE, "surface gone composes");
	check(scene.machine.state == KWL_OVERLAY_COMPOSED && scene.machine.memory == NULL, "nothing watched");
	scene.facts.surface = 0U;
	scene.facts.memory = NULL;
	pass_at(&scene, 20000U, 0U);
	kwl_overlay_machine_answer(&scene.machine, 20010U, KWL_OVERLAY_ANSWER_REFUSED, &change);
	check(!change.changed, "a late answer is nothing");

	/* Destroyed while waiting. */
	scene_start(&scene);
	to_entering(&scene, 1000U);
	answer_at(&scene, 1110U, KWL_OVERLAY_ANSWER_REFUSED);
	kwl_overlay_machine_forget(&scene.machine, 1U, 1200U, &change);
	check(change.from == KWL_OVERLAY_BACKOFF && change.to == KWL_OVERLAY_COMPOSED, "backoff forgotten");
}

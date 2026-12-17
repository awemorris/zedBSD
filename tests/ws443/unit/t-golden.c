/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The golden test of the driver: fixed series of operations on the X9's
 * controller, with everything the driver wrote kept in a text and compared
 * with the text kept in golden/x9.txt.  It pins the driver's behaviour, not
 * its correctness: a change that must not alter what the hardware sees (a
 * rearrangement of the code) leaves the text as it is, and a change that
 * does alter it shows the first line that differs.
 *
 * Each series is a scene with a world of its own, and each of its steps
 * closes a section of the text:
 *   main            attach and set-up; a playback on the speaker with a
 *                   volume change and a mute; a headset plugged in with a
 *                   playback and a recording; unplugged; a playback that
 *                   survives a suspend and a resume; an amplifier that
 *                   reports a short circuit; detach
 *   jack-unknown    a plug whose type cannot be read: the route is both
 *   setup-suspend   a suspend and a resume before the node is published, so
 *                   the set-up runs a second time
 *   resume-relid0   a resume of a codec that lost its state
 *   dirty-volume    a volume set while the controller sleeps, written later
 *   restart         a resume whose first steps fail and are tried again
 *   lost            the codec leaves the bus and comes back
 *   bus-reset       a rebuild that fails and goes to the recovery, which
 *                   resets the bus
 *   probe-fail      the peripheral is not the supported codec
 *   poll-link       the link's status is read by the worker's poll, with no
 *                   interrupt
 *   shutdown        the shutdown hook with a playback running
 *   detach-busy     a detach that is refused while the node is open and
 *                   while the framework refuses to unregister it
 *
 * What is kept: the writes of the controller's registers, the writes of the
 * SoundWire manager's registers (the command words to the codec among them),
 * the writes to the two amplifiers and the words written in their memories,
 * and the whole log, with the measured times hidden.  The reads and the
 * clock are not kept: how many times a state is polled depends on the speed
 * of the host.  The test waits for each step to come to an end before it
 * closes the section, so what lands in a section does not depend on the
 * speed either.  The addresses of the stream lists are the host's and are
 * hidden.  A log or a record of the amplifiers that outgrows its buffer is a
 * failure, not a silent loss.
 *
 * The link's interrupt reaches the driver by its interrupt handler, which the
 * test runs on its own thread; the worker's poll of the link control register
 * is shown no pending bit, except in the scene that tests the poll, where
 * exactly one read of it sees the bit.  Without that, whether the poll or the
 * handler came first would change the writes from one run to the next.
 *
 * To record the text again after a change of the behaviour that was meant:
 *
 *     GOLDEN_RECORD=1 bash tests/ws443/run-unit.sh t-golden
 *
 * That writes tests/ws443/golden/x9.txt (the two builds the script makes write
 * the same text; the last to finish stays).  Read the difference with git
 * diff before it is committed.  GOLDEN_FILE names another file to compare
 * with or to write.
 */

#define main audio_test_main
#include "t-audio.c"
#undef main

#include "golden.c"

/* The recording stream and its data interface. */
#define CAP_INDEX	0U
#define CAP_BASE	(0x80U + 0x20U * CAP_INDEX)
#define CAP_STS		(CAP_BASE + 0x03U)
#define CAP_DPIB	(0x1084U + 0x20U * CAP_INDEX)

/* The codec's registers the test sets to make a plug. */
#define CODEC_TIP	0x10028U
#define CODEC_HS_STAT	0x10048U
#define CODEC_MSM_INT	0x1B018U

/* The codec's interrupt causes of the jack, and what the type detect reports. */
#define MSM_PLUG	0x00000004U
#define MSM_UNPLUG	0x00000008U
#define TYPE_HEADSET	4U

/* The amplifier's interrupt register and the bit of the short circuit. */
#define A_EINT_1	0x0000E010U
#define A_SHORT		0x80000000U

#define SETTLE_MS	10000U

/* The codec's reset indicator and the SPI master's set-up register. */
#define CODEC_RELID		0x300CU
#define CODEC_TRAN_CONFIG6	0x16224U

/*
 * What the record does with the world's register writes: the world's access
 * function is called under a lock of the record's own, so the order the
 * record keeps is the order the model saw.
 */
static pthread_mutex_t io_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Set by the poll scene: the next read of the link status by the worker sees the pending bit. */
static unsigned poll_once;

/*
 * The lists of the streams are in the host's memory, and the registers that
 * hold their addresses (the low and the high half) hold what the host's
 * allocator gave: only the alignment of the low half is kept.
 */
static uint32_t
address_hide(
	uint32_t offset,
	uint32_t value)
{
	unsigned stream;

	for (stream = 0; stream < 6U; stream++) {
		if (offset == 0x80U + 0x20U * stream + 0x18U)
			return value & 0x7FU;
		if (offset == 0x80U + 0x20U * stream + 0x1CU)
			return 0;
	}
	return value;
}

static uint32_t
golden_io(
	void *context,
	int write,
	unsigned width,
	uint32_t offset,
	uint32_t value)
{
	uint32_t result;

	pthread_mutex_lock(&io_mutex);
	result = world_io(context, write, width, offset, value);
	if (write != 0 && in_cadence(offset) == 0)
		golden_reg_write(width, offset, address_hide(offset, value));

	/*
	 * The link's interrupt reaches the driver by its interrupt handler,
	 * which the test runs on its own thread.  The worker's poll of the
	 * link control register is not shown the pending bit: whether the
	 * poll or the handler came first would change the writes that follow,
	 * from one run to the next.
	 */
	if (write == 0 && offset == LCTL && !pthread_equal(pthread_self(), main_thread)) {
		result &= ~LCTL_INTSTS;
		if (A_GET(poll_once) != 0U) {
			A_SET(poll_once, 0);
			result |= LCTL_INTSTS;
		}
	}
	pthread_mutex_unlock(&io_mutex);
	return result;
}

/* The expected file: next to the test's directory, or the one the environment names. */
static const char *
golden_path(void)
{
	static char path[512];
	const char *tail;
	const char *name;
	size_t head;

	name = getenv("GOLDEN_FILE");
	if (name != NULL && name[0] != '\0')
		return name;
	tail = strstr(__FILE__, "unit/t-golden.c");
	if (tail == NULL) {
		fake_fail(__FILE__, __LINE__, "cannot place the expected file from %s", __FILE__);
		return "x9.txt";
	}
	head = (size_t)(tail - __FILE__);
	snprintf(path, sizeof(path), "%.*sgolden/x9.txt", (int)head, __FILE__);
	return path;
}

/* Closes a section of the record. */
static void
mark(
	const char *name)
{
	pthread_mutex_lock(&world_mutex);
	golden_mark(name, &manager, &amp_spi);
	pthread_mutex_unlock(&world_mutex);
}

/*
 * Waits until the worker has nothing left to do: no request is pending and
 * the controller is in the ready state, for twenty looks in a row.
 */
static void
settle(void)
{
	struct ace_controller *ctl;
	unsigned long flags;
	unsigned requests;
	unsigned quiet;
	unsigned waited;

	ctl = controller();
	quiet = 0;
	for (waited = 0; waited < SETTLE_MS && quiet < 20U; waited++) {
		flags = spin_lock_irqsave(&ctl->irq_lock);
		requests = ctl->requests;
		spin_unlock_irqrestore(&ctl->irq_lock, flags);
		if (requests == 0U && state_now() == ACE_STATE_READY)
			quiet++;
		else
			quiet = 0;
		usleep(1000);
	}
	CHECK(quiet >= 20U);
}

/* Waits until a line is in the log one more time than it was. */
static int
wait_log_more(
	const char *text,
	unsigned before,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (fake_log_count(text) > before)
			return 1;
		usleep(1000);
	}
	return fake_log_count(text) > before;
}

static void
route_get(
	enum cs42l43_out *out,
	enum cs42l43_in *in,
	enum cs42l43_jack *jack)
{
	struct ace_controller *ctl;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	*out = ctl->route_out;
	*in = ctl->route_in;
	*jack = ctl->jack;
	mutex_unlock(&ctl->ctl_mutex);
}

static int
wait_route(
	enum cs42l43_out out_want,
	enum cs42l43_in in_want,
	enum cs42l43_jack jack_want,
	unsigned ms)
{
	enum cs42l43_out out;
	enum cs42l43_in in;
	enum cs42l43_jack jack;
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		route_get(&out, &in, &jack);
		if (out == out_want && in == in_want && jack == jack_want)
			return 1;
		usleep(1000);
	}
	route_get(&out, &in, &jack);
	return out == out_want && in == in_want && jack == jack_want;
}

static unsigned
byte_get(
	uint32_t address)
{
	unsigned value;

	pthread_mutex_lock(&world_mutex);
	value = sdwmodel_peripheral_get_byte(&manager, 0, address);
	pthread_mutex_unlock(&world_mutex);
	return value;
}

/* Raises the link's interrupt and waits until the worker has served it. */
static void
link_kick(void)
{
	unsigned waited;

	A_SET(link_pending, 1);
	A_SET(intsts_value, ACE_INTSTS_GIS);
	(void)fake_pci_irq_fire(&pci);
	A_SET(intsts_value, 0);
	for (waited = 0; waited < 20000U && A_GET(link_pending) != 0U; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(link_pending), 0);
}

/* The codec reports a jack interrupt; waits until the worker has acknowledged it. */
static void
jack_event(
	unsigned tip,
	unsigned type,
	uint32_t cause)
{
	unsigned waited;

	pthread_mutex_lock(&world_mutex);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_TIP, tip != 0U ? 0x0CU : 0U);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_HS_STAT, type);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_MSM_INT, cause);
	sdwmodel_peripheral_set_byte(&manager, 0, 0x40, 0x04);
	manager.peripheral[0].alert = 1;
	pthread_mutex_unlock(&world_mutex);

	link_kick();
	for (waited = 0; waited < 20000U && byte_get(0x40) != 0U; waited++)
		usleep(1000);
	CHECK_EQ_U32(byte_get(0x40), 0);

	/* The peripheral stops asking, and the manager sees that. */
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].alert = 0;
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_MSM_INT, 0);
	pthread_mutex_unlock(&world_mutex);
	link_kick();
}

/* The hardware completes one fragment of the recording. */
static void
cap_fragment(void)
{
	pthread_mutex_lock(&world_mutex);
	mem_put(CAP_DPIB, 4, (mem_get(CAP_DPIB, 4) + FRAGMENT) % RING_BYTES);
	mem_put(CAP_STS, 1, mem_get(CAP_STS, 1) | STS_BCIS);
	A_SET(intsts_value, 1U << CAP_INDEX);
	pthread_mutex_unlock(&world_mutex);
	CHECK_EQ_INT(fake_pci_irq_fire(&pci), 1);
	A_SET(intsts_value, 0);
}

static void
volume_set(
	unsigned left,
	unsigned right)
{
	struct audio_volume volume;

	volume.left = left;
	volume.right = right;
	volume.muted = 0;
	volume.reserved = 0;
	CHECK_EQ_INT(fake_audio_volume_set(&volume), 0);
}

/* Waits until the amplifier is held (paused for good until the next start). */
static int
wait_amp_held(
	unsigned bit,
	unsigned ms)
{
	struct ace_controller *ctl;
	unsigned held;
	unsigned waited;

	ctl = controller();
	held = 0;
	for (waited = 0; waited < ms; waited++) {
		mutex_lock(&ctl->ctl_mutex);
		held = ctl->amp_held;
		mutex_unlock(&ctl->ctl_mutex);
		if ((held & bit) != 0U)
			return 1;
		usleep(1000);
	}
	return 0;
}

/* Waits until the stream is running. */
static int
wait_running(
	unsigned ms)
{
	struct snapshot s;
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		snap(&s);
		if (s.state == ACE_STREAM_RUNNING)
			return 1;
		usleep(1000);
	}
	snap(&s);
	return s.state == ACE_STREAM_RUNNING;
}

static void
fragments(
	unsigned count)
{
	unsigned index;

	for (index = 0; index < count; index++)
		hw_fragment();
}

static void
volume_mute(
	unsigned left,
	unsigned right,
	unsigned muted)
{
	struct audio_volume volume;

	volume.left = left;
	volume.right = right;
	volume.muted = muted;
	volume.reserved = 0;
	CHECK_EQ_INT(fake_audio_volume_set(&volume), 0);
}

static int
wait_out(
	enum cs42l43_out want,
	unsigned ms)
{
	enum cs42l43_out out;
	enum cs42l43_in in;
	enum cs42l43_jack jack;
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		route_get(&out, &in, &jack);
		if (out == want)
			return 1;
		usleep(1000);
	}
	route_get(&out, &in, &jack);
	return out == want;
}


/* ------------------------------------------------------------------ */

/* The gate that holds the worker inside its next sleep until the test lets it go. */
static unsigned gate_armed;
static unsigned gate_held;
static unsigned gate_released;
static pthread_mutex_t gate_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;

static void
gate_hook(void)
{
	if (pthread_equal(pthread_self(), main_thread))
		return;
	if (A_GET(gate_armed) == 0U)
		return;
	pthread_mutex_lock(&gate_mutex);
	if (A_GET(gate_armed) != 0U) {
		A_SET(gate_armed, 0);
		A_SET(gate_held, 1);
		while (A_GET(gate_released) == 0U)
			pthread_cond_wait(&gate_cond, &gate_mutex);
		A_SET(gate_held, 0);
	}
	pthread_mutex_unlock(&gate_mutex);
}

static void
gate_arm(void)
{
	pthread_mutex_lock(&gate_mutex);
	A_SET(gate_released, 0);
	A_SET(gate_held, 0);
	A_SET(gate_armed, 1);
	fake_usleep_hook = gate_hook;
	pthread_mutex_unlock(&gate_mutex);
}

static int
gate_wait(
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (A_GET(gate_held) != 0U)
			return 1;
		usleep(1000);
	}
	return A_GET(gate_held) != 0U;
}

static void
gate_release(void)
{
	pthread_mutex_lock(&gate_mutex);
	A_SET(gate_released, 1);
	pthread_cond_broadcast(&gate_cond);
	pthread_mutex_unlock(&gate_mutex);
	fake_usleep_hook = NULL;
}

static int suspend_result;

static void *
suspend_main(
	void *argument)
{
	(void)argument;
	suspend_result = fake_pci_suspend(&pci);
	return NULL;
}

static unsigned
flags_now(void)
{
	return ace_pci_flags(controller());
}

/* Starts a scene: a new world, the record's section for it, the attach. */
static void
scene_world(
	const char *name)
{
	world();
	fake_mmio_set(golden_io, NULL);
	A_SET(poll_once, 0);
	golden_scene(name);
}

static void
scene_attach(void)
{
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));
	CHECK(wait_jack(5000));
	settle();
	mark("attach");
}

static void
scene_up(
	const char *name)
{
	scene_world(name);
	scene_attach();
}

/* The detach and what must hold at the end of every scene. */
static void
scene_down(void)
{
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	mark("detach");
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_audio_registered(), 0);
	CHECK_EQ_U32(fake_dma_live(), 0);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	CHECK_EQ_INT(A_GET(lock_violations), 0);
	CHECK_EQ_INT(sim.bad_starts, 0);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	world_free();
}

/* Waits for the rebuild or the recovery that follows a resume to end with the stream running. */
static void
wait_back(
	const char *done,
	unsigned before)
{
	CHECK(wait_log_more(done, before, 20000));
	CHECK(wait_state(ACE_STATE_READY, 20000));
	CHECK(wait_jack(20000));
	CHECK(wait_running(20000));
	settle();
}

static void
sim_set(
	unsigned *field,
	unsigned value)
{
	pthread_mutex_lock(&world_mutex);
	*field = value;
	pthread_mutex_unlock(&world_mutex);
}

static void
codec_word_set(
	uint32_t address,
	uint32_t value)
{
	pthread_mutex_lock(&world_mutex);
	sdwmodel_peripheral_set_word(&manager, 0, address, value);
	pthread_mutex_unlock(&world_mutex);
}

/* ------------------------------------------------------------------ */

static void
scene_main(void)
{
	unsigned rebuilds;
	unsigned protections;

	scene_up("main");

	/* A playback on the speaker, nothing being plugged in. */
	CHECK_EQ_INT(fake_audio_prepare(0), 0);
	CHECK_EQ_INT(fake_audio_start(0), 0);
	settle();
	mark("play-start");
	fragments(3);
	mark("play-fragments");
	volume_set(50, 25);
	settle();
	mark("volume");
	volume_mute(50, 25, 1);
	settle();
	mark("mute");
	volume_mute(50, 25, 0);
	settle();
	mark("unmute");
	fake_audio_close(0);
	settle();
	mark("play-stop");

	/* A headset: the output goes to the headphone and the microphone to the headset. */
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	CHECK(wait_route(CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, CS42L43_PLUG_HEADSET, 20000));
	settle();
	mark("plug");
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(2);
	settle();
	mark("headset-play");
	CHECK_EQ_INT(fake_audio_open(1), 0);
	CHECK(wait_route(CS42L43_OUT_HEADPHONE, CS42L43_IN_HEADSET_MIC, CS42L43_PLUG_HEADSET, 20000));
	cap_fragment();
	cap_fragment();
	settle();
	mark("headset-capture");
	fake_audio_close(1);
	fake_audio_close(0);
	settle();
	mark("headset-stop");

	/* The headset is taken out. */
	jack_event(0, 0, MSM_UNPLUG);
	CHECK(wait_route(CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, CS42L43_PLUG_NONE, 20000));
	settle();
	mark("unplug");

	/* A playback survives a suspend and a resume. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fake_audio_application_advance(0, 64U * RING_BYTES);
	fragments(2);
	settle();
	mark("suspend-play");
	rebuilds = fake_log_count("ace: rebuild done in");
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_SUSPENDED);
	mark("suspend");
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	wait_back("ace: rebuild done in", rebuilds);
	mark("resume");
	fake_audio_close(0);
	settle();
	mark("resume-stop");

	/* An amplifier reports a short circuit while the speaker plays: it is paused. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	settle();
	protections = fake_log_count("cs35l56: amp 1 protection event");
	pthread_mutex_lock(&world_mutex);
	ampmodel_set(&amp_spi.amp[1], A_EINT_1, A_SHORT);
	pthread_mutex_unlock(&world_mutex);
	CHECK(wait_log_more("cs35l56: amp 1 protection event", protections, 20000));
	CHECK(wait_amp_held(2U, 20000));
	settle();
	mark("amp-failure");
	fake_audio_close(0);
	settle();
	mark("amp-stop");

	scene_down();
}

/* A plug whose type the codec never reports: the jack cannot be read and both outputs play. */
static void
scene_jack_unknown(void)
{
	scene_up("jack-unknown");
	sim_set(&sim.hs_silent, 1);
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	CHECK(wait_log("ace: jack read failed: ", 20000));
	CHECK(wait_out(CS42L43_OUT_BOTH, 20000));
	settle();
	mark("plug-unreadable");
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(2);
	settle();
	mark("both-play");
	fake_audio_close(0);
	settle();
	mark("both-stop");
	sim_set(&sim.hs_silent, 0);
	jack_event(0, 0, MSM_UNPLUG);
	CHECK(wait_out(CS42L43_OUT_SPEAKER, 20000));
	settle();
	mark("unplug");
	scene_down();
}

/* A suspend while the set-up sleeps, before the node is published; the resume runs the set-up again. */
static void
scene_setup_suspend(void)
{
	pthread_t thread;
	unsigned waited;

	scene_world("setup-suspend");
	gate_arm();
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(gate_wait(5000));
	mark("attach-held");

	suspend_result = -1;
	CHECK_EQ_INT(pthread_create(&thread, NULL, suspend_main, NULL), 0);
	for (waited = 0; waited < 5000U && (flags_now() & ACE_FLAG_SUSPENDING) == 0U; waited++)
		usleep(1000);
	CHECK((flags_now() & ACE_FLAG_SUSPENDING) != 0U);
	gate_release();
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(suspend_result, 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_SUSPENDED);
	CHECK_EQ_INT(fake_log_count("ace: setup done in"), 0);
	mark("suspend");

	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log("ace: setup done in", 20000));
	CHECK(wait_state(ACE_STATE_READY, 20000));
	CHECK(wait_jack(20000));
	settle();
	mark("resume");
	scene_down();
}

/* The codec lost its state while the controller slept: the reset indicator is 0. */
static void
scene_resume_relid0(void)
{
	unsigned rebuilds;

	scene_up("resume-relid0");
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(2);
	settle();
	mark("play");
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	mark("suspend");
	codec_word_set(CODEC_RELID, 0);
	codec_word_set(CODEC_TRAN_CONFIG6, 0);
	rebuilds = fake_log_count("ace: rebuild done in");
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	wait_back("ace: rebuild done in", rebuilds);
	mark("resume");
	fake_audio_close(0);
	settle();
	mark("stop");
	scene_down();
}

/* A volume set while the controller sleeps is kept and written after the resume. */
static void
scene_dirty_volume(void)
{
	struct ace_controller *ctl;
	unsigned rebuilds;
	unsigned waited;
	unsigned dirty;

	scene_up("dirty-volume");
	ctl = controller();
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(2);
	settle();
	mark("play");
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	mark("suspend");
	volume_set(40, 60);
	mark("volume-kept");
	rebuilds = fake_log_count("ace: rebuild done in");
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	wait_back("ace: rebuild done in", rebuilds);
	dirty = 1;
	for (waited = 0; waited < 5000U && dirty != 0U; waited++) {
		mutex_lock(&ctl->ctl_mutex);
		dirty = ctl->volume_dirty[0];
		mutex_unlock(&ctl->ctl_mutex);
		usleep(1000);
	}
	CHECK_EQ_U32(dirty, 0);
	settle();
	mark("resume");
	fake_audio_close(0);
	settle();
	mark("stop");
	scene_down();
}

/* A resume whose first steps fail: the worker tries again until it works, then rebuilds. */
static void
scene_restart(void)
{
	unsigned rebuilds;

	scene_up("restart");
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(4);
	settle();
	mark("play");
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	mark("suspend");
	sim_set(&sim.crst_stuck, 2);
	rebuilds = fake_log_count("ace: rebuild done in");
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log("ace: restart attempt 2: 0\n", 20000));
	wait_back("ace: rebuild done in", rebuilds);
	mark("resume");
	fake_audio_close(0);
	settle();
	mark("stop");
	scene_down();
}

/* The codec leaves the bus and comes back: the recovery boots it again and restarts the stream. */
static void
scene_lost(void)
{
	unsigned recovers;

	scene_up("lost");
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(6);
	settle();
	mark("play");
	codec_word_set(CODEC_RELID, 0);
	codec_word_set(CODEC_TRAN_CONFIG6, 0);
	recovers = fake_log_count("ace: recover done in");
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].reset_pending = 1;
	manager.peripheral[0].reset_gone_at_us = fake_clock_us();
	manager.peripheral[0].reset_back_at_us = fake_clock_us() + 300000U;
	pthread_mutex_unlock(&world_mutex);
	link_kick();
	wait_back("ace: recover done in", recovers);
	mark("recover");
	fake_audio_close(0);
	settle();
	mark("stop");
	scene_down();
}

/* A rebuild that cannot find the codec goes to the recovery, which resets the bus. */
static void
scene_bus_reset(void)
{
	unsigned recovers;

	scene_up("bus-reset");
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(2);
	settle();
	mark("play");
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	mark("suspend");
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].reset_pending = 1;
	manager.peripheral[0].reset_gone_at_us = fake_clock_us();
	manager.peripheral[0].reset_back_at_us = fake_clock_us() + 2600000U;
	pthread_mutex_unlock(&world_mutex);
	recovers = fake_log_count("ace: recover done in");
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log("ace: recover bus reset attempt 1: 0\n", 30000));
	wait_back("ace: recover done in", recovers);
	mark("recover");
	fake_audio_close(0);
	settle();
	mark("stop");
	scene_down();
}

/* The peripheral is not the supported codec: the set-up stops at the identification. */
static void
scene_probe_fail(void)
{
	scene_world("probe-fail");
	codec_word_set(0x3000, 0x12345678U);
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup stopped at identify: ", 20000));
	CHECK(wait_state(ACE_STATE_SETUP_FAILED, 20000));
	usleep(50000);
	mark("attach-failed");
	scene_down();
}

/* The link is read by the worker's poll, with no interrupt: one read sees the pending bit. */
static void
scene_poll_link(void)
{
	unsigned waited;

	scene_up("poll-link");
	CHECK((flags_now() & ACE_FLAG_POLL_LCTL) != 0U);

	/* A plug: the codec asks, and the poll finds it. */
	pthread_mutex_lock(&world_mutex);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_TIP, 0x0CU);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_HS_STAT, TYPE_HEADSET);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_MSM_INT, MSM_PLUG);
	sdwmodel_peripheral_set_byte(&manager, 0, 0x40, 0x04);
	manager.peripheral[0].alert = 1;
	pthread_mutex_unlock(&world_mutex);
	A_SET(poll_once, 1);
	for (waited = 0; waited < 20000U && (A_GET(poll_once) != 0U || byte_get(0x40) != 0U); waited++)
		usleep(1000);
	CHECK_EQ_U32(A_GET(poll_once), 0);
	CHECK_EQ_U32(byte_get(0x40), 0);
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].alert = 0;
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_MSM_INT, 0);
	pthread_mutex_unlock(&world_mutex);
	A_SET(poll_once, 1);
	for (waited = 0; waited < 20000U && A_GET(poll_once) != 0U; waited++)
		usleep(1000);
	CHECK_EQ_U32(A_GET(poll_once), 0);
	CHECK(wait_route(CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, CS42L43_PLUG_HEADSET, 20000));
	settle();
	mark("plug");
	scene_down();
}

/* The shutdown hook with a stream running; the framework closes the stream after it. */
static void
scene_shutdown(void)
{
	const struct drv_pci_driver *driver;

	scene_up("shutdown");
	CHECK_EQ_INT(fake_audio_open(0), 0);
	hw_fragment();
	settle();
	mark("play");
	driver = fake_pci_driver();
	CHECK(driver != NULL && driver->shutdown != NULL);
	driver->shutdown(&pci);
	mark("shutdown");
	fake_audio_close(0);
	mark("stop");
	scene_down();
}

/* A detach refused while the node is open, and while the framework refuses to unregister it. */
static void
scene_detach_busy(void)
{
	scene_up("detach-busy");
	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(1);
	settle();
	mark("play");
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), EBUSY);
	CHECK_EQ_INT(fake_log_count("ace: detach busy: unregister\n"), 1);
	settle();
	mark("detach-refused");
	fake_audio_close(0);
	settle();
	mark("stop");
	fake_audio_busy_unregisters(1);
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), EBUSY);
	settle();
	mark("detach-refused-again");
	scene_down();
}

int
main(void)
{
	main_thread = pthread_self();
	fake_kern_reset();
	golden_start(golden_path());
	scene_main();
	scene_jack_unknown();
	scene_setup_suspend();
	scene_resume_relid0();
	scene_dirty_volume();
	scene_restart();
	scene_lost();
	scene_bus_reset();
	scene_probe_fail();
	scene_poll_link();
	scene_shutdown();
	scene_detach_busy();
	(void)golden_finish();
	return fake_kern_finish() != 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The golden test of the driver: a fixed series of operations on the X9's
 * controller, with everything the driver wrote kept in a text and compared
 * with the text kept in golden/x9.txt.  It pins the driver's behaviour, not
 * its correctness: a change that must not alter what the hardware sees (a
 * rearrangement of the code) leaves the text as it is, and a change that
 * does alter it shows the first line that differs.
 *
 * The series, each step closing a section of the text:
 *   attach     the attach and the set-up, to the ready state
 *   play-*     a playback on the speaker: start, fragments, stop
 *   volume     a change of the volume while the playback runs
 *   plug       a headset is plugged into the jack
 *   headset-*  a playback and a recording on the headset
 *   unplug     the headset is taken out
 *   suspend    a playback runs, the controller suspends
 *   resume     the controller resumes and the stopped playback starts again
 *   amp-*      an amplifier reports a protection event and is paused
 *   detach     the detach
 *
 * What is kept: the writes of the controller's registers, the writes of the
 * SoundWire manager's registers (the command words to the codec among them),
 * the writes to the two amplifiers and the whole log, with the measured times
 * hidden.  The reads and the clock are not kept: how many times a state is
 * polled depends on the speed of the host.  The test waits for each step to
 * come to an end before it closes the section, so what lands in a section
 * does not depend on the speed either.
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

/*
 * What the record does with the world's register writes: the world's access
 * function is called under a lock of the record's own, so the order the
 * record keeps is the order the model saw.
 */
static pthread_mutex_t io_mutex = PTHREAD_MUTEX_INITIALIZER;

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
		golden_reg_write(width, offset, value);

	/*
	 * The link's interrupt reaches the driver by its interrupt handler,
	 * which the test runs on its own thread.  The worker's poll of the
	 * link control register is not shown the pending bit: whether the
	 * poll or the handler came first would change the writes that follow,
	 * from one run to the next.
	 */
	if (write == 0 && offset == LCTL && !pthread_equal(pthread_self(), main_thread))
		result &= ~LCTL_INTSTS;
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
test_x9(void)
{
	unsigned rebuilds;
	unsigned protections;

	world();
	fake_mmio_set(golden_io, NULL);
	golden_start(golden_path());
	CHECK_EQ_INT(fake_pci_attach(&pci, 0), 0);
	CHECK(wait_log("ace: setup done in", 5000));
	CHECK(wait_state(ACE_STATE_READY, 5000));
	CHECK(wait_jack(5000));
	settle();
	mark("attach");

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
	CHECK(wait_log_more("ace: rebuild done in", rebuilds, 10000));
	CHECK(wait_state(ACE_STATE_READY, 10000));
	CHECK(wait_jack(10000));
	CHECK(wait_running(10000));
	settle();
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

	/* The detach. */
	CHECK_EQ_INT(fake_pci_detach(&pci, 0), 0);
	mark("detach");
	CHECK_EQ_U32(fake_pci_device_held(&pci), 0);
	CHECK_EQ_INT(fake_audio_registered(), 0);
	CHECK_EQ_U32(fake_dma_live(), 0);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);
	CHECK_EQ_INT(A_GET(lock_violations), 0);
	CHECK_EQ_INT(sim.bad_starts, 0);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	(void)golden_finish();
	world_free();
}

int
main(void)
{
	main_thread = pthread_self();
	fake_kern_reset();
	test_x9();
	return fake_kern_finish() != 0;
}

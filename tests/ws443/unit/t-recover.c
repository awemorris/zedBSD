/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the controller's recovery and rebuild, against the world of
 * the audio test: the controller, the manager with the codec behind it, the
 * playback stream model and the audio framework's fake.
 *
 * What the tests expect is worked out from the rules, not from the code.
 * A suspend puts a running stream aside (STALLED), undoes a prepared one
 * (IDLE) and stops the hardware; a resume of a controller whose node exists
 * runs the rebuild, which finds the codec again, boots it, writes its route
 * back and starts the stalled stream again at the fragment the framework
 * counted: the first entry of the list is then the ring plus that fragment
 * times 4096, and the framework's position and the driver's are in the same
 * fragment.  A peripheral that vanishes unexpectedly is looked for up to
 * three times, 5 seconds each, then the bus is reset once, then the
 * controller is BROKEN with the node kept; a failed rebuild goes straight to
 * the bus reset.  A restart that works hands over to the rebuild.  A broken
 * controller moves a stalled stream on by one fragment every 21 ms so its
 * writer does not wait for ever.
 */

#define main audio_test_main
#include "t-audio.c"
#undef main

/* The controller's reset indicator register in the codec's address space. */
#define CODEC_RELID		0x300CU
#define CODEC_TRAN_CONFIG6	0x16224U

/*
 * The gate that holds the worker inside its next sleep until the test lets
 * it go, so a test can look at the controller while a job is half done.
 */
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
	if (A_GET(gate_armed) == 0)
		return;

	pthread_mutex_lock(&gate_mutex);
	if (A_GET(gate_armed) != 0) {
		A_SET(gate_armed, 0);
		A_SET(gate_held, 1);
		pthread_cond_broadcast(&gate_cond);
		while (A_GET(gate_released) == 0)
			pthread_cond_wait(&gate_cond, &gate_mutex);
		A_SET(gate_held, 0);
		pthread_cond_broadcast(&gate_cond);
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
		if (A_GET(gate_held) != 0)
			return 1;
		usleep(1000);
	}
	return A_GET(gate_held) != 0;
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

/*
 * Counts a log line of the form "<prefix><number or text>: <error>" with
 * the error number of this host.
 */
static unsigned
log_error_count(
	const char *prefix,
	int error)
{
	char line[160];

	snprintf(line, sizeof(line), "%s: %d\n", prefix, error);
	return fake_log_count(line);
}

static int
wait_log_error(
	const char *prefix,
	int error,
	unsigned ms)
{
	char line[160];

	snprintf(line, sizeof(line), "%s: %d\n", prefix, error);
	return wait_log(line, ms);
}

/* Waits until the rebuild of a resumed controller is over. */
static void
settle_rebuild(void)
{
	CHECK(wait_log("ace: rebuild done in", 10000));
	CHECK(wait_state(ACE_STATE_READY, 10000));
	CHECK(wait_jack(10000));
}

/* Waits until the worker has written a volume that was set while it could not be. */
static int
wait_clean(
	unsigned ms)
{
	struct ace_controller *ctl;
	unsigned dirty;
	unsigned waited;

	ctl = controller();
	dirty = 1;
	for (waited = 0; waited < ms; waited++) {
		mutex_lock(&ctl->ctl_mutex);
		dirty = ctl->volume_dirty[0];
		mutex_unlock(&ctl->ctl_mutex);
		if (dirty == 0U)
			return 1;
		usleep(1000);
	}
	return 0;
}

/* Waits until the stream is running again. */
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

/* Makes the peripheral leave the bus now and come back, reset, after us microseconds. */
static void
codec_vanish(
	unsigned us)
{
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].reset_pending = 1;
	manager.peripheral[0].reset_gone_at_us = fake_clock_us();
	manager.peripheral[0].reset_back_at_us = fake_clock_us() + us;
	pthread_mutex_unlock(&world_mutex);
}

static void
codec_forever_gone(void)
{
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].reset_pending = 0;
	manager.peripheral[0].present = 0;
	pthread_mutex_unlock(&world_mutex);
}

static void
codec_back(void)
{
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].present = 1;
	sdwmodel_peripheral_reset(&manager, 0);
	pthread_mutex_unlock(&world_mutex);
}

static void
codec_set_word(
	uint32_t address,
	uint32_t value)
{
	pthread_mutex_lock(&world_mutex);
	sdwmodel_peripheral_set_word(&manager, 0, address, value);
	pthread_mutex_unlock(&world_mutex);
}

static void
crst_stuck_set(
	unsigned count)
{
	pthread_mutex_lock(&world_mutex);
	sim.crst_stuck = count;
	pthread_mutex_unlock(&world_mutex);
}

static void
spk_silent_set(
	unsigned on)
{
	pthread_mutex_lock(&world_mutex);
	sim.spk_silent = on;
	pthread_mutex_unlock(&world_mutex);
}

static void
pll_silent_set(
	unsigned on)
{
	pthread_mutex_lock(&world_mutex);
	sim.pll_silent = on;
	pthread_mutex_unlock(&world_mutex);
}

static void
nak_after_chen_set(
	unsigned count)
{
	pthread_mutex_lock(&world_mutex);
	sim.nak_after_chen = count;
	pthread_mutex_unlock(&world_mutex);
}

static enum ace_out
route_out_now(void)
{
	struct ace_controller *ctl;
	enum ace_out out;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	out = ctl->route_out;
	mutex_unlock(&ctl->ctl_mutex);
	return out;
}

static int
wait_route_out(
	enum ace_out want,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (route_out_now() == want)
			return 1;
		usleep(1000);
	}
	return route_out_now() == want;
}

/* Holds the worker once the tweeter amplifiers are enabled during route restore. */
static void
route_gate_hook(void)
{
	if (pthread_equal(pthread_self(), main_thread))
		return;
	if (A_GET(gate_armed) == 0)
		return;
	if ((codec_word(0x10124) & 3U) != 3U)
		return;

	pthread_mutex_lock(&gate_mutex);
	if (A_GET(gate_armed) != 0) {
		A_SET(gate_armed, 0);
		A_SET(gate_held, 1);
		pthread_cond_broadcast(&gate_cond);
		while (A_GET(gate_released) == 0)
			pthread_cond_wait(&gate_cond, &gate_mutex);
		A_SET(gate_held, 0);
		pthread_cond_broadcast(&gate_cond);
	}
	pthread_mutex_unlock(&gate_mutex);
}

static void
route_gate_arm(void)
{
	pthread_mutex_lock(&gate_mutex);
	A_SET(gate_released, 0);
	A_SET(gate_held, 0);
	A_SET(gate_armed, 1);
	fake_usleep_hook = route_gate_hook;
	pthread_mutex_unlock(&gate_mutex);
}

static void
route_gate_unblock(void)
{
	pthread_mutex_lock(&gate_mutex);
	A_SET(gate_released, 1);
	pthread_cond_broadcast(&gate_cond);
	pthread_mutex_unlock(&gate_mutex);
}

static int quiesce_result;

static void *
quiesce_main(
	void *argument)
{
	struct ace_controller *ctl;

	ctl = argument;
	quiesce_result = ace_setup_quiesce(ctl, 5000);
	return NULL;
}

static void
link_pending_set(
	unsigned value)
{
	A_SET(link_pending, value);
}

/* Fires the stream's fragments and checks the framework counted them. */
static void
fragments(
	unsigned count)
{
	unsigned index;

	for (index = 0; index < count; index++)
		hw_fragment();
}

/* Waits for the framework's interrupt count to reach a value. */
static int
wait_interrupts(
	unsigned count,
	unsigned ms)
{
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		if (fake_audio_interrupts(0) >= count)
			return 1;
		usleep(1000);
	}
	return fake_audio_interrupts(0) >= count;
}

/*
 * A running stream survives a suspend and a resume: it stalls with the
 * hardware stopped and the clock returned, and the rebuild starts it again
 * at the fragment the framework counted.
 */
static void
test_suspend_running(void)
{
	struct ace_controller *ctl;
	struct snapshot s;
	unsigned stale;
	unsigned runs;

	up();
	ctl = controller();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK(wait_route_out(ACE_OUT_SPEAKER, 5000));

	/* The application has written far ahead, so the hardware never overtakes it. */
	fake_audio_application_advance(0, 64U * RING_BYTES);
	fragments(5);
	fake_audio_check_position(0);

	stale = sim.stale_reads;
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_SUSPENDED);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_STALLED);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(s.irq_running, 0);
	CHECK_EQ_U32(s.irq_frag_done, 5);
	CHECK(s.ring != NULL);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, 0);
	CHECK_EQ_U32(sim.stale_reads, stale);
	CHECK_EQ_INT(fake_log_count("ace: stream 2 voided"), 0);

	/*
	 * What was asked while the controller slept is stale: a request for
	 * the link and an amplifier check do not touch the stopped link, and
	 * a request to recover is dropped when the resume starts its job.
	 */
	ace_setup_request(ctl, ACE_REQ_EVENT | ACE_REQ_AMP_CHECK | ACE_REQ_RECOVER);
	usleep(50000);
	CHECK_EQ_U32(reg32(LCTL) & (LCTL_INTEN | SPA), 0);
	CHECK_EQ_INT(A_GET(sdw_accesses_without_power), 0);

	runs = sim.run_rises;
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK_EQ_INT(fake_log_count("ace: recover "), 0);
	CHECK_EQ_INT(fake_log_count("ace: rebuild failed"), 0);
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3"), 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: devid 0x42a43 rev 0x7 mcu patched fw 0x2105 bios 0 lock no\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: stream 2 resume at frag 5 dpib 0\n"), 1);

	/* The stream runs again from the fragment the framework counted. */
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_held, 1);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_U32(s.irq_running, 1);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	CHECK_EQ_INT(route_out_now(), ACE_OUT_SPEAKER);
	CHECK_EQ_U32(codec_word(0x10124) & 3U, 3);
	CHECK_EQ_U32(sim.run_rises, runs + 1U);
	CHECK(sim.entry0 == fake_audio_ring_bus(0) + 5U * FRAGMENT);
	CHECK_EQ_U32(reg16(PCMSYCM), 0x0110);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 0);
	fake_audio_check_position(0);
	hw_fragment();
	CHECK_EQ_U32(fake_audio_interrupts(0), 6);
	fake_audio_check_position(0);
	CHECK_EQ_U32(ctl->volume_dirty[0], 0);

	/* A second round works the same. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK(wait_running(5000));
	CHECK(sim.entry0 == fake_audio_ring_bus(0) + 6U * FRAGMENT);
	fake_audio_check_position(0);
	CHECK_EQ_U32(fake_audio_underruns(0), 0);

	fake_audio_close(0);
	check_idle_hw();
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/*
 * A stream that was prepared but not started is undone by the suspend; the
 * start that follows the resume fails and the hardware is not touched.
 */
static void
test_suspend_prepared(void)
{
	unsigned runs;

	up();

	CHECK_EQ_INT(fake_audio_prepare(0), 0);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	CHECK_EQ_INT(fake_log_count("ace: stream 2 voided by suspend\n"), 1);
	check_idle_hw();

	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();

	runs = sim.run_rises;
	CHECK_EQ_INT(fake_audio_start(0), EIO);
	CHECK_EQ_U32(sim.run_rises, runs);
	check_idle_hw();

	/* The next open works from the beginning of the ring. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK(sim.entry0 == fake_audio_ring_bus(0));
	fake_audio_close(0);
	check_idle_hw();
	down();
}

/*
 * The holder closes while the controller sleeps: the stop forgets the ring
 * and the rebuild finds nothing to start.
 */
static void
test_close_while_suspended(void)
{
	unsigned runs;

	up();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(3);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	runs = sim.run_rises;

	fake_audio_close(0);
	check_idle_hw();

	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK_EQ_U32(sim.run_rises, runs);
	check_idle_hw();
	CHECK_EQ_U32(ace_stream_position(controller()->dir[0].hda), 0);
	down();
}

/*
 * The holder closes while the rebuild is under way, before the stream is
 * started again: the rebuild does not start it, so no DMA goes to the ring
 * the framework frees.
 */
static void
test_close_while_rebuilding(void)
{
	unsigned runs;

	up();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(2);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	runs = sim.run_rises;

	gate_arm();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(gate_wait(5000));
	CHECK_EQ_INT(state_now(), ACE_STATE_REBUILDING);

	fake_audio_close(0);
	check_idle_hw();

	gate_release();
	settle_rebuild();
	CHECK_EQ_U32(sim.run_rises, runs);
	check_idle_hw();
	down();
}

/*
 * A resume whose first steps fail is retried by the worker; the restart that
 * works hands over to the rebuild, which starts the stream again.
 */
static void
test_restart_then_rebuild(void)
{
	up();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(4);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);

	fake_log_clear();
	crst_stuck_set(2);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK_EQ_INT(fake_log_count("ace: resume deferred at controller-reset: 110\n"), 1);
	CHECK(wait_log("ace: restart attempt 2: 0\n", 5000));
	settle_rebuild();
	CHECK(wait_running(5000));
	CHECK(sim.entry0 == fake_audio_ring_bus(0) + 4U * FRAGMENT);
	fake_audio_check_position(0);
	CHECK_EQ_INT(fake_log_count("ace: restart failed"), 0);

	fake_audio_close(0);
	check_idle_hw();
	down();
}

/*
 * Three failed restarts leave the controller BROKEN with the node: prepare
 * fails, the stalled stream's writer is kept going one fragment at a time,
 * and a later suspend and resume build everything again.
 */
static void
test_broken_and_rebuilt(void)
{
	struct ace_controller *ctl;
	struct snapshot s;
	unsigned count;
	unsigned waited;

	up();
	ctl = controller();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(3);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);

	fake_log_clear();
	crst_stuck_set(100);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_state(ACE_STATE_BROKEN, 10000));
	CHECK_EQ_INT(fake_log_count("ace: restart attempt 3: 110\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: restart failed at controller-reset: 110\n"), 1);
	CHECK_EQ_U32(ace_pci_flags(ctl) & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP), 0);
	CHECK_EQ_INT(fake_audio_registered(), 1);

	/* The stalled stream's writer goes on: the worker counts a fragment about every 21 ms. */
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_STALLED);
	CHECK(wait_interrupts(3U + 5U, 5000));
	fake_audio_check_position(0);

	/* Prepare of a new stream is refused while the controller is broken. */
	mutex_lock(&ctl->ctl_mutex);
	CHECK_EQ_INT(ace_setup_wait_ready(ctl, 0, ACE_READY_PREPARE, 1000), EIO);
	mutex_unlock(&ctl->ctl_mutex);

	/* A volume set while broken is kept and marked. */
	{
		struct audio_volume volume;

		volume.left = 50;
		volume.right = 50;
		volume.muted = 0;
		volume.reserved = 0;
		CHECK_EQ_INT(fake_audio_volume_set(&volume), 0);
		CHECK_EQ_U32(ctl->volume_dirty[0], 1);
	}

	/* The next suspend only stops what is already stopped; the resume builds it again. */
	crst_stuck_set(0);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_SUSPENDED);
	count = fake_audio_interrupts(0);
	for (waited = 0; waited < 100; waited++)
		usleep(1000);
	CHECK_EQ_U32(fake_audio_interrupts(0), count);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK(wait_running(5000));
	fake_audio_check_position(0);
	CHECK(sim.entry0 == fake_audio_ring_bus(0) + (count % FRAGMENTS) * FRAGMENT);

	/* The volume reached the codec: 50 percent is step 0x1E2, and the mark is gone. */
	CHECK(wait_clean(5000));
	CHECK_EQ_U32(ctl->codec_fn.codec.volume_left, 0x1E2);
	CHECK_EQ_U32(ctl->volume_dirty[0], 0);

	fake_audio_close(0);
	check_idle_hw();
	down();
}

/*
 * A peripheral that leaves the bus and comes back is looked for again: the
 * stream is put aside, the codec is booted again and the stream restarts at
 * the fragment the framework counted.
 */
static void
test_lost_recovers(void)
{
	struct snapshot s;
	unsigned runs;

	up();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(6);
	runs = sim.run_rises;

	/* The codec was reset: the indicator is 0 and the SPI master's set-up is gone. */
	codec_set_word(CODEC_RELID, 0);
	codec_set_word(CODEC_TRAN_CONFIG6, 0);

	fake_log_clear();
	codec_vanish(300000);
	link_pending_set(1);
	CHECK(wait_log("ace: recover lost attempt 1: 0\n", 10000));
	link_pending_set(0);
	CHECK(wait_log("ace: recover done in", 10000));
	CHECK(wait_running(5000));

	CHECK_EQ_INT(state_now(), ACE_STATE_READY);
	CHECK_EQ_INT(fake_log_count("ace: recover lost attempt 2"), 0);
	CHECK_EQ_INT(fake_log_count("ace: recover bus reset"), 0);
	CHECK_EQ_U32(sim.run_rises, runs + 1U);
	CHECK(sim.entry0 == fake_audio_ring_bus(0) + 6U * FRAGMENT);
	snap(&s);
	CHECK_EQ_U32(s.pll_held, 1);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	fake_audio_check_position(0);
	hw_fragment();
	CHECK_EQ_U32(fake_audio_interrupts(0), 7);
	fake_audio_check_position(0);

	/* The reset indicator was 0, so the SPI master was set up again (15 = FIFO of 16 bytes minus 1). */
	CHECK_EQ_U32(codec_word(CODEC_TRAN_CONFIG6) & 0xFFU, 15);

	/* The codec was booted again and the data flows. */
	CHECK_EQ_U32(codec_word(CODEC_RELID) & 0xFFU, 0x0F);
	CHECK_EQ_INT(fake_log_count("ace: stream 2 voided"), 0);

	fake_audio_close(0);
	check_idle_hw();
	down();
}

/*
 * A peripheral that leaves the bus in the middle of an amplifier's register
 * read comes back with that amplifier still selected, unless its chip was
 * reset too.  Either way the frames after the recovery are whole: the model
 * of the SPI master refuses a transfer that goes on inside an old select.
 */
static void
test_lost_in_frame(void)
{
	unsigned chip_reset;
	unsigned frames;
	unsigned waited;
	unsigned gone;

	for (chip_reset = 0; chip_reset < 2U; chip_reset++) {
		up();

		CHECK_EQ_INT(fake_audio_open(0), 0);
		fragments(2);
		fake_log_clear();

		/* The worker's look at the playing amplifiers is cut short. */
		pthread_mutex_lock(&world_mutex);
		if (chip_reset != 0U) {
			sdwmodel_peripheral_set_word(&manager, 0, CODEC_RELID, 0);
			sdwmodel_peripheral_set_word(&manager, 0, CODEC_TRAN_CONFIG6, 0);
		}
		sim.vanish_in_frame = 1;
		pthread_mutex_unlock(&world_mutex);
		gone = 0;
		for (waited = 0; waited < 10000U && gone == 0U; waited++) {
			usleep(1000);
			pthread_mutex_lock(&world_mutex);
			gone = sim.vanish_in_frame == 0U;
			pthread_mutex_unlock(&world_mutex);
		}
		CHECK(gone != 0U);

		link_pending_set(1);
		CHECK(wait_log("ace: recover done in", 10000));
		link_pending_set(0);
		CHECK(wait_running(5000));

		/* The amplifiers are reached again. */
		pthread_mutex_lock(&world_mutex);
		frames = amp_spi.frame_count;
		pthread_mutex_unlock(&world_mutex);
		CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
		CHECK_EQ_INT(fake_pci_resume(&pci), 0);
		settle_rebuild();
		CHECK(wait_running(5000));
		pthread_mutex_lock(&world_mutex);
		CHECK(amp_spi.frame_count > frames);
		CHECK_EQ_INT(amp_spi.selected, -1);
		pthread_mutex_unlock(&world_mutex);

		fake_audio_close(0);
		check_idle_hw();
		down();
	}
}

/*
 * A peripheral that does not come back is looked for three times, then the
 * bus is reset once; when that fails too the controller is BROKEN, the node
 * stays and the stalled stream is kept moving.
 */
static void
test_lost_gives_up(void)
{
	struct ace_controller *ctl;

	up();
	ctl = controller();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(2);

	fake_log_clear();
	codec_forever_gone();
	link_pending_set(1);
	CHECK(wait_state(ACE_STATE_BROKEN, 20000));
	link_pending_set(0);

	CHECK_EQ_INT(log_error_count("ace: recover lost attempt 1", ETIMEDOUT), 1);
	CHECK_EQ_INT(log_error_count("ace: recover lost attempt 2", ETIMEDOUT), 1);
	CHECK_EQ_INT(log_error_count("ace: recover lost attempt 3", ETIMEDOUT), 1);
	CHECK_EQ_INT(fake_log_count("ace: recover lost attempt 4"), 0);
	CHECK_EQ_INT(log_error_count("ace: recover bus reset attempt 1", ETIMEDOUT), 1);
	CHECK_EQ_INT(log_error_count("ace: recover failed at enumerate", ETIMEDOUT), 1);
	CHECK_EQ_INT(fake_log_count("ace: recover done"), 0);
	CHECK_EQ_U32(ace_pci_flags(ctl) & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP), 0);
	CHECK_EQ_INT(fake_audio_registered(), 1);
	CHECK_EQ_INT(ctl->dir[0].state, ACE_STREAM_STALLED);
	CHECK_EQ_U32(ctl->setup.bus_reset_done, 1);

	/* The stalled stream's writer goes on. */
	CHECK(wait_interrupts(2U + 4U, 5000));
	fake_audio_check_position(0);

	/* The peripheral returns; a suspend and a resume build the controller again. */
	codec_back();
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK(wait_running(5000));
	fake_audio_check_position(0);

	fake_audio_close(0);
	check_idle_hw();
	down();
}

/*
 * A rebuild that cannot find the codec goes to the recovery, which starts
 * with the bus reset; the codec comes back after the reset and the stream
 * runs again.
 */
static void
test_rebuild_failure_recovers(void)
{
	struct snapshot s;

	up();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK(wait_route_out(ACE_OUT_SPEAKER, 5000));
	fragments(2);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);

	/* The codec is away for longer than the rebuild waits, and back before the recovery gives up. */
	fake_log_clear();
	codec_vanish(2600000);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log_error("ace: rebuild failed at enumerate", ETIMEDOUT, 10000));
	CHECK(wait_log("ace: recover bus reset attempt 1: 0\n", 10000));
	CHECK(wait_log("ace: recover done in", 10000));
	CHECK(wait_state(ACE_STATE_READY, 10000));
	CHECK_EQ_INT(fake_log_count("ace: rebuild done"), 0);
	CHECK_EQ_INT(fake_log_count("ace: recover lost"), 0);
	CHECK(wait_running(5000));
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_held, 1);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_INT(route_out_now(), ACE_OUT_SPEAKER);
	CHECK_EQ_U32(codec_word(0x10124) & 3U, 3);
	CHECK(sim.entry0 == fake_audio_ring_bus(0) + 2U * FRAGMENT);
	fake_audio_check_position(0);

	fake_audio_close(0);
	check_idle_hw();
	down();
}

/*
 * A controller routed to the speaker with no stream running survives a
 * suspend and a resume: the route is restored under a temporary clock
 * reference and the clock is stopped again once the rebuild finishes.
 */
static void
test_suspend_idle_speaker(void)
{
	up();

	/* Ensures the speaker route is established and then drops all streams. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK(wait_route_out(ACE_OUT_SPEAKER, 5000));
	fake_audio_close(0);
	check_idle_hw();
	CHECK_EQ_INT(route_out_now(), ACE_OUT_SPEAKER);

	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	CHECK_EQ_INT(state_now(), ACE_STATE_SUSPENDED);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK_EQ_INT(fake_log_count("ace: rebuild failed"), 0);
	CHECK_EQ_INT(fake_log_count("ace: recover "), 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: clock put without a reference"), 0);
	CHECK_EQ_INT(route_out_now(), ACE_OUT_SPEAKER);
	CHECK_EQ_U32(codec_word(0x10124) & 3U, 3);
	check_idle_hw();

	/* Playback works after the idle resume. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	hw_fragment();
	fake_audio_check_position(0);
	fake_audio_close(0);
	check_idle_hw();
	down();
}

/*
 * The temporary clock reference taken during revive is skipped when there is
 * no route, reports stage "clock" when acquiring it fails, and is always
 * dropped on route failure, route cancellation and unpark failure.
 */
static void
test_revive_clock_balance(void)
{
	struct ace_controller *ctl;
	struct snapshot s;
	pthread_t thread;
	unsigned waited;

	up();
	ctl = controller();

	/* With no route set, revive does not start the PLL. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	mutex_lock(&ctl->ctl_mutex);
	ctl->route_out = ACE_OUT_NONE;
	ctl->route_in = ACE_IN_NONE;
	mutex_unlock(&ctl->ctl_mutex);
	pll_silent_set(1);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log("ace: rebuild done in", 10000));
	CHECK(wait_state(ACE_STATE_READY, 10000));
	CHECK(wait_jack(10000));
	CHECK_EQ_INT(fake_log_count("ace: rebuild failed"), 0);
	CHECK_EQ_INT(route_out_now(), ACE_OUT_NONE);
	pll_silent_set(0);
	ace_setup_request(ctl, 0);
	CHECK(wait_route_out(ACE_OUT_SPEAKER, 5000));
	check_idle_hw();

	/* A clock start failure reports stage "clock" and leaves no reference. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK(wait_route_out(ACE_OUT_SPEAKER, 5000));
	fragments(2);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	pll_silent_set(1);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_state(ACE_STATE_BROKEN, 10000));
	CHECK_EQ_INT(log_error_count("ace: rebuild failed at clock", ETIMEDOUT), 1);
	CHECK_EQ_INT(log_error_count("ace: recover failed at clock", ETIMEDOUT), 1);
	snap(&s);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: clock put without a reference"), 0);
	pll_silent_set(0);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK(wait_running(5000));

	/* A route failure drops the clock reference before returning. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	spk_silent_set(1);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_state(ACE_STATE_BROKEN, 10000));
	CHECK_EQ_INT(log_error_count("ace: rebuild failed at route", ETIMEDOUT), 1);
	CHECK_EQ_INT(log_error_count("ace: recover failed at route", ETIMEDOUT), 1);
	snap(&s);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: clock put without a reference"), 0);
	spk_silent_set(0);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	settle_rebuild();
	CHECK(wait_running(5000));

	/* A cancel during route restore drops the clock reference without power_off. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	spk_silent_set(1);
	route_gate_arm();
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(gate_wait(10000));
	quiesce_result = -1;
	CHECK_EQ_INT(pthread_create(&thread, NULL, quiesce_main, ctl), 0);
	for (waited = 0; waited < 5000U && (ace_pci_flags(ctl) & ACE_FLAG_SUSPENDING) == 0U; waited++)
		usleep(1000);
	CHECK((ace_pci_flags(ctl) & ACE_FLAG_SUSPENDING) != 0U);
	route_gate_unblock();
	CHECK_EQ_INT(pthread_join(thread, NULL), 0);
	CHECK_EQ_INT(quiesce_result, 0);
	fake_usleep_hook = NULL;
	snap(&s);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);
	CHECK_EQ_INT(fake_log_count("ace: rebuild failed"), 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: clock put without a reference"), 0);
	spk_silent_set(0);
	mutex_lock(&ctl->ctl_mutex);
	ace_setup_unquiesce(ctl, ACE_JOB_NONE);
	mutex_unlock(&ctl->ctl_mutex);
	CHECK(wait_state(ACE_STATE_READY, 10000));
	CHECK(wait_running(5000));
	snap(&s);
	CHECK_EQ_U32(s.pll_refs, 1);

	/* An unpark failure drops the clock reference before returning. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	nak_after_chen_set(2);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_state(ACE_STATE_BROKEN, 10000));
	nak_after_chen_set(0);
	nak_off();
	CHECK_EQ_INT(fake_log_count("ace: rebuild failed at unpark:"), 1);
	CHECK_EQ_INT(fake_log_count("ace: recover failed at unpark:"), 1);
	snap(&s);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: clock put without a reference"), 0);

	fake_audio_close(0);
	down();
}

/*
 * A job that an interruption left unfinished is taken up again from the
 * state: a rebuild, and a recovery.
 */
static void
test_requeue(void)
{
	struct ace_controller *ctl;

	up();
	ctl = controller();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(2);

	/* The state says a rebuild was under way and nothing asks for a job. */
	fake_log_clear();
	mutex_lock(&ctl->ctl_mutex);
	ctl->dir[0].state = ACE_STREAM_RUNNING;
	ace_setup_set_state(ctl, ACE_STATE_REBUILDING);
	mutex_unlock(&ctl->ctl_mutex);
	ace_setup_request(ctl, 0);

	/*
	 * The codec is still numbered, so it does not attach at the default
	 * number and the rebuild fails; the recovery resets the bus and
	 * succeeds.
	 */
	CHECK(wait_log_error("ace: rebuild failed at enumerate", ETIMEDOUT, 10000));
	CHECK(wait_log("ace: recover bus reset attempt 1: 0\n", 10000));
	CHECK(wait_state(ACE_STATE_READY, 10000));
	CHECK(wait_running(5000));

	/* The state says a recovery was under way. */
	fake_log_clear();
	mutex_lock(&ctl->ctl_mutex);
	ctl->setup.recover_from = ACE_STATE_PUBLISHED;
	ctl->setup.recover_attempt = 0;
	ctl->setup.bus_reset_done = 0;
	ace_setup_set_state(ctl, ACE_STATE_RECOVERING);
	mutex_unlock(&ctl->ctl_mutex);
	ace_setup_request(ctl, 0);
	CHECK(wait_log("ace: recover done in", 20000));
	CHECK(wait_state(ACE_STATE_PUBLISHED, 10000));
	CHECK_EQ_INT(log_error_count("ace: recover lost attempt 1", ETIMEDOUT), 1);
	CHECK_EQ_INT(log_error_count("ace: recover lost attempt 2", ETIMEDOUT), 1);
	CHECK_EQ_INT(log_error_count("ace: recover lost attempt 3", ETIMEDOUT), 1);
	CHECK_EQ_INT(fake_log_count("ace: recover bus reset attempt 1: 0\n"), 1);
	CHECK(wait_running(5000));
	fake_audio_check_position(0);

	fake_audio_close(0);
	check_idle_hw();
	down();
}

/*
 * A detach of a controller that is BROKEN touches no register of the link.
 */
static void
test_detach_broken(void)
{
	struct ace_controller *ctl;

	up();
	ctl = controller();

	CHECK_EQ_INT(fake_audio_open(0), 0);
	fragments(1);
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	crst_stuck_set(100);
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_state(ACE_STATE_BROKEN, 10000));
	CHECK_EQ_U32(ace_pci_flags(ctl) & (ACE_FLAG_LINK_ON | ACE_FLAG_CTRL_UP), 0);

	/* The framework closes the stream after the detach has withdrawn the node: first the close. */
	fake_audio_close(0);
	crst_stuck_set(0);
	down();
}

int
main(void)
{
	main_thread = pthread_self();
	fake_kern_reset();
	test_suspend_running();
	test_suspend_prepared();
	test_close_while_suspended();
	test_close_while_rebuilding();
	test_restart_then_rebuild();
	test_broken_and_rebuilt();
	test_lost_recovers();
	test_lost_in_frame();
	test_lost_gives_up();
	test_rebuild_failure_recovers();
	test_suspend_idle_speaker();
	test_revive_clock_balance();
	test_requeue();
	test_detach_broken();
	return fake_kern_finish() != 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the recording stream and of the jack, against the world of the
 * audio test: the controller, the manager with the codec behind it, the
 * stream model and the audio framework's fake.
 *
 * What the tests expect is worked out from the rules, not from the code.
 * The recording stream is the first stream of the controller (index 0, tag
 * 1) and runs through the manager's data interface 3: its map register is
 * the capture bit, the highest channel 1 and the tag 1, 0x8110, and the
 * link's ownership bit of the tag is not touched.  A recording turns the
 * microphone on in the codec when it starts and off when it stops: the
 * built-in one reads the second PDM input through decimators 3 and 4 (the
 * capture port's inputs 0x12 and 0x13, the input enable 0x30), the headset's
 * one reads the converter through decimator 1 for both channels (0x10 and
 * 0x10, the input enable 0x01).  Stopping the recording does not mute the
 * playback and stopping the playback does not stop the recording.
 *
 * A plug in the jack makes the codec report an interrupt; the worker reads
 * it, finds the plug and sets the route: a headphone or a headset takes the
 * output alone and a headset also the input, anything else leaves the
 * built-in microphone.  The end of a type detect is no plug.
 */

#define main audio_test_main
#include "t-audio.c"
#undef main

/* The recording stream and its data interface. */
#define CAP_INDEX	0U
#define CAP_BASE	(0x80U + 0x20U * CAP_INDEX)
#define CAP_CTL		CAP_BASE
#define CAP_STS		(CAP_BASE + 0x03U)
#define CAP_DPIB	(0x1084U + 0x20U * CAP_INDEX)
#define CAP_BDLPL	(CAP_BASE + 0x18U)
#define CAP_BDLPU	(CAP_BASE + 0x1CU)
#define CAP_PCMSYCM	(SDW_BASE + 0x22U)
#define CAP_PORT	1U

/* The codec's registers the tests look at. */
#define CODEC_DP1_CH1	0xC280U
#define CODEC_DP1_CH2	0xC290U
#define CODEC_BLOCK_EN3	0x10108U
#define CODEC_TIP	0x10028U
#define CODEC_HS_STAT	0x10048U
#define CODEC_MSM_INT	0x1B018U

/* The codec's interrupt causes of the jack. */
#define MSM_PLUG	0x00000004U
#define MSM_UNPLUG	0x00000008U
#define MSM_DETECT_DONE	0x00000200U

/* What the type detect reports for each plug. */
#define TYPE_HEADPHONE	2U
#define TYPE_HEADSET	4U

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

/* What the driver holds for the recording stream. */
static void
snap_cap(
	struct snapshot *out)
{
	struct ace_controller *ctl;
	unsigned long flags;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	out->state = ctl->dir[1].state;
	out->pll_held = ctl->dir[1].pll_held;
	out->pll_refs = ctl->codec_fn.codec.pll_refs;
	out->ring = ctl->dir[1].ring;
	out->ctl_state = ctl->state;
	mutex_unlock(&ctl->ctl_mutex);
	mutex_lock(&ace_test_bus(ctl)->lock);
	out->port_state = ace_test_ports(ctl)->state[1];
	mutex_unlock(&ace_test_bus(ctl)->lock);
	flags = spin_lock_irqsave(&ctl->irq_lock);
	out->irq_running = ctl->irq_running[1];
	out->irq_frag_done = ctl->irq_frag_done[1];
	spin_unlock_irqrestore(&ctl->irq_lock, flags);
}

/* Checks that the recording stream itself has nothing left, whatever else runs. */
static void
check_cap_gone(void)
{
	struct snapshot s;

	snap_cap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_IDLE);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.irq_running, 0);
	CHECK(s.ring == NULL);
	CHECK_EQ_U32(s.port_state, PORT_IDLE);
	CHECK_EQ_U32(reg8(CAP_CTL) & CTL_RUN, 0);
	CHECK_EQ_U32(reg32(ACE_REG_INTCTL) & (1U << CAP_INDEX), 0);
	CHECK_EQ_U32(reg16(CAP_PCMSYCM), 0);
}

/* Checks that nothing of the recording's preparation is left, with nothing else running. */
static void
check_cap_idle(void)
{
	struct snapshot s;

	check_cap_gone();
	snap_cap(&s);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(reg16(LOSIDV), 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);
}

/* The route's choice the driver holds. */
static void
route_get(
	enum ace_out *out,
	enum ace_in *in,
	enum ace_jack *jack)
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
wait_route_in(
	enum ace_in want,
	unsigned ms)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		route_get(&out, &in, &jack);
		if (in == want)
			return 1;
		usleep(1000);
	}
	route_get(&out, &in, &jack);
	return in == want;
}

static int
wait_route_out(
	enum ace_out want,
	unsigned ms)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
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

static int
wait_jack_is(
	enum ace_jack want,
	unsigned ms)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	unsigned waited;

	for (waited = 0; waited < ms; waited++) {
		route_get(&out, &in, &jack);
		if (jack == want)
			return 1;
		usleep(1000);
	}
	route_get(&out, &in, &jack);
	return jack == want;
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

static void
alert_set(
	unsigned on)
{
	pthread_mutex_lock(&world_mutex);
	manager.peripheral[0].alert = (int)on;
	pthread_mutex_unlock(&world_mutex);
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
	for (waited = 0; waited < 20000 && A_GET(link_pending) != 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(A_GET(link_pending), 0);
}

/*
 * The codec reports a jack interrupt: its registers say what is plugged
 * in, its status says why it asked, and the manager sees the peripheral
 * ask for service.  Waits until the peripheral's report has been
 * acknowledged, then lets it stop asking.
 */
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
	for (waited = 0; waited < 20000 && byte_get(0x40) != 0U; waited++)
		usleep(1000);
	CHECK_EQ_U32(byte_get(0x40), 0);

	/* The peripheral stops asking, and the manager sees that. */
	alert_set(0);
	pthread_mutex_lock(&world_mutex);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_MSM_INT, 0);
	pthread_mutex_unlock(&world_mutex);
	link_kick();
}

/* The recording opens, runs, counts its fragments and stops. */
static void
test_capture_lifecycle(void)
{
	struct snapshot s;
	struct ace_controller *ctl;
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	uint64_t bdl;
	uint64_t entry;
	unsigned index;

	up();
	ctl = controller();

	/* Nothing is plugged in and nothing records: the input is off. */
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(jack, ACE_JACK_NONE);
	CHECK_EQ_INT(in, ACE_IN_NONE);

	CHECK_EQ_INT(fake_audio_open(1), 0);
	snap_cap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_held, 1);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_U32(s.irq_running, 1);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);

	/* The stream's own registers and the manager's interface 3. */
	CHECK_EQ_U32(reg8(CAP_CTL) & CTL_RUN, CTL_RUN);
	CHECK_EQ_U32((reg32(CAP_CTL) >> 20) & 0xFU, 1);
	CHECK_EQ_U32(reg32(ACE_REG_INTCTL) & 1U, 1);
	CHECK_EQ_U32(reg16(CAP_PCMSYCM), 0x8110);
	CHECK_EQ_U32(reg16(PCMSYCM), 0);
	CHECK_EQ_U32(reg16(LOSIDV), 0);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, 0);
	CHECK_EQ_U32(byte_codec_chen(), 0);
	CHECK_EQ_U32(byte_get(0x120) | byte_get(0x130), 3);

	/* The first list entry is the start of the ring. */
	bdl = ((uint64_t)mem_get(CAP_BDLPU, 4) << 32) | mem_get(CAP_BDLPL, 4);
	entry = 0;
	CHECK_EQ_INT(fake_audio_bdl_reader(NULL, bdl, &entry), 0);
	CHECK(entry == fake_audio_ring_bus(1));

	/* The built-in microphone is on, on the second PDM input. */
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_INTERNAL_MIC);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x12);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH2), 0x13);
	CHECK_EQ_U32(codec_word(CODEC_BLOCK_EN3), 0x30);
	CHECK_EQ_INT(fake_log_count("cs42l43: internal mic on pdm 2\n"), 1);
	CHECK_EQ_U32(ctl->pch_dmic, 0);
	CHECK_EQ_INT(fake_log_count("ace: internal mic is a PCH DMIC; not supported without the DSP\n"), 0);

	/* The framework counts the fragments and the position agrees. */
	for (index = 0; index < 3U; index++)
		cap_fragment();
	CHECK_EQ_U32(fake_audio_interrupts(1), 3);
	fake_audio_check_position(1);
	CHECK_EQ_U32(fake_audio_interrupts(0), 0);

	/* Closing stops the recording and puts everything back. */
	fake_audio_close(1);
	check_cap_idle();
	check_idle_hw();
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_NONE);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH2), 0);
	CHECK_EQ_U32(codec_word(CODEC_BLOCK_EN3), 0);
	CHECK_EQ_INT(ctl->dir[1].state, ACE_STREAM_IDLE);

	/* A second recording runs the same. */
	CHECK_EQ_INT(fake_audio_open(1), 0);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x12);
	fake_audio_close(1);
	check_cap_idle();
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/* A recording and a playback run apart: stopping one leaves the other as it was. */
static void
test_capture_with_playback(void)
{
	struct ace_controller *ctl;
	struct snapshot s;
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	enum ace_out out_before;

	up();
	ctl = controller();

	/* The playback first, then the recording. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	route_get(&out_before, &in, &jack);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 0);
	CHECK_EQ_INT(fake_audio_open(1), 0);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(out, out_before);
	CHECK_EQ_INT(in, ACE_IN_INTERNAL_MIC);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 0);
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_refs, 2);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	CHECK_EQ_U32(reg16(PCMSYCM), 0x0110);
	CHECK_EQ_U32(reg16(CAP_PCMSYCM), 0x8110);
	CHECK_EQ_U32(reg16(LOSIDV), 1U << PLAY_TAG);

	/* Stopping the recording leaves the playback running and unmuted. */
	fake_audio_close(1);
	check_cap_gone();
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 0);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, CTL_RUN);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(out, out_before);
	CHECK_EQ_INT(in, ACE_IN_NONE);
	hw_fragment();
	CHECK_EQ_U32(fake_audio_interrupts(0), 1);

	/* The recording again, then the playback stops first. */
	CHECK_EQ_INT(fake_audio_open(1), 0);
	fake_audio_close(0);
	snap_cap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_refs, 1);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	CHECK_EQ_U32(reg8(CAP_CTL) & CTL_RUN, CTL_RUN);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 1);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_INTERNAL_MIC);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x12);
	cap_fragment();
	CHECK_EQ_U32(fake_audio_interrupts(1), 1);

	/* A playback starts beside the recording that runs. */
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 0);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_INTERNAL_MIC);
	fake_audio_close(0);
	fake_audio_close(1);
	check_cap_idle();
	check_idle_hw();
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

/* A recording that fails to start puts back what it did, twice in a row. */
static void
test_capture_start_failure(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	unsigned round;

	up();
	for (round = 0; round < 2U; round++) {
		CHECK_EQ_INT(fake_audio_prepare(1), 0);
		sim.nak_after_cap_chen = 1;
		CHECK(fake_audio_start(1) != 0);
		nak_off();
		sim.nak_after_cap_chen = 0;
		check_cap_idle();
		route_get(&out, &in, &jack);
		CHECK_EQ_INT(in, ACE_IN_NONE);
	}

	/* A prepare that fails in its clock does the same. */
	sim.pll_silent = 1;
	CHECK(fake_audio_prepare(1) != 0);
	sim.pll_silent = 0;
	check_cap_idle();

	/* Then a recording goes through. */
	CHECK_EQ_INT(fake_audio_open(1), 0);
	CHECK_EQ_U32(byte_get(0x120) | byte_get(0x130), 3);
	fake_audio_close(1);
	check_cap_idle();
	down();
}

/* A recording that a suspend put aside starts again where the framework counted. */
static void
test_capture_park(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	struct snapshot s;
	uint64_t bdl;
	uint64_t entry;
	unsigned index;

	up();
	CHECK_EQ_INT(fake_audio_open(1), 0);
	for (index = 0; index < 5U; index++)
		cap_fragment();

	park(ACE_PARK_SUSPEND);
	snap_cap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_STALLED);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(s.irq_running, 0);
	CHECK_EQ_U32(s.irq_frag_done, 5);
	CHECK_EQ_U32(s.port_state, PORT_IDLE);
	CHECK(s.ring != NULL);
	CHECK_EQ_U32(reg8(CAP_CTL) & CTL_RUN, 0);
	CHECK_EQ_U32(reg16(CAP_PCMSYCM), 0);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_NONE);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0);

	/* A failure to start again leaves it stalled, as it was. */
	sim.nak_after_cap_chen = 1;
	CHECK(unpark() != 0);
	nak_off();
	sim.nak_after_cap_chen = 0;
	snap_cap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_STALLED);
	CHECK_EQ_U32(s.pll_held, 0);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(s.irq_frag_done, 5);
	CHECK_EQ_U32(reg8(CAP_CTL) & CTL_RUN, 0);

	/* Then it runs from the fragment the framework counted, and the microphone is on. */
	CHECK_EQ_INT(unpark(), 0);
	snap_cap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.pll_held, 1);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	bdl = ((uint64_t)mem_get(CAP_BDLPU, 4) << 32) | mem_get(CAP_BDLPL, 4);
	entry = 0;
	CHECK_EQ_INT(fake_audio_bdl_reader(NULL, bdl, &entry), 0);
	CHECK(entry == fake_audio_ring_bus(1) + 5U * FRAGMENT);
	CHECK_EQ_U32(reg16(CAP_PCMSYCM), 0x8110);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_INTERNAL_MIC);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x12);
	fake_audio_check_position(1);
	cap_fragment();
	CHECK_EQ_U32(fake_audio_interrupts(1), 6);
	fake_audio_check_position(1);

	fake_audio_close(1);
	check_cap_idle();

	/* A recording that was only prepared is undone. */
	CHECK_EQ_INT(fake_audio_prepare(1), 0);
	park(ACE_PARK_SUSPEND);
	CHECK_EQ_INT(fake_log_count("ace: stream 0 voided by suspend\n"), 1);
	check_cap_idle();
	CHECK_EQ_INT(fake_audio_start(1), EIO);
	check_cap_idle();
	down();
}

/* A plug of each kind sets the output and the input. */
static void
test_jack_route(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	struct snapshot s;
	unsigned amps;
	struct ace_controller *ctl;

	up();
	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	amps = ctl->amp_ready;
	mutex_unlock(&ctl->ctl_mutex);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(jack, ACE_JACK_NONE);
	CHECK_EQ_INT(out, amps != 0U ? ACE_OUT_SPEAKER : ACE_OUT_HEADPHONE);

	/* The recording runs on the built-in microphone with nothing plugged in. */
	CHECK_EQ_INT(fake_audio_open(1), 0);
	CHECK_EQ_INT(fake_audio_open(0), 0);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x12);

	/* A headphone takes the output; the microphone stays the built-in one. */
	jack_event(1, TYPE_HEADPHONE, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADPHONE, 20000));
	CHECK(wait_route_out(ACE_OUT_HEADPHONE, 20000));
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_INTERNAL_MIC);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack headphone type 2\n"), 1);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x12);

	/* Unplugged, the output goes back and the streams went on running. */
	jack_event(0, 0, MSM_UNPLUG);
	CHECK(wait_jack_is(ACE_JACK_NONE, 20000));
	CHECK(wait_route_out(amps != 0U ? ACE_OUT_SPEAKER : ACE_OUT_HEADPHONE, 20000));

	/* A headset takes the output and the microphone changes to its own. */
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADSET, 20000));
	CHECK(wait_route_out(ACE_OUT_HEADPHONE, 20000));
	CHECK(wait_route_in(ACE_IN_HEADSET_MIC, 20000));
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x10);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH2), 0x10);
	CHECK_EQ_U32(codec_word(CODEC_BLOCK_EN3), 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack headset type 4\n"), 1);

	/* Taken out, the built-in microphone returns while the recording runs. */
	jack_event(0, 0, MSM_UNPLUG);
	CHECK(wait_jack_is(ACE_JACK_NONE, 20000));
	CHECK(wait_route_in(ACE_IN_INTERNAL_MIC, 20000));
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x12);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH2), 0x13);
	CHECK_EQ_U32(codec_word(CODEC_BLOCK_EN3), 0x30);

	/* Neither stream was stopped by any of this. */
	snap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	CHECK_EQ_U32(reg8(STREAM_CTL) & CTL_RUN, CTL_RUN);
	snap_cap(&s);
	CHECK_EQ_INT(s.state, ACE_STREAM_RUNNING);
	CHECK_EQ_U32(s.port_state, PORT_ENABLED);
	CHECK_EQ_U32(reg8(CAP_CTL) & CTL_RUN, CTL_RUN);
	CHECK_EQ_U32(ctl->codec_fn.codec.muted, 0);
	hw_fragment();
	cap_fragment();
	CHECK_EQ_U32(fake_audio_interrupts(0), 1);
	CHECK_EQ_U32(fake_audio_interrupts(1), 1);

	/* A headset plugged in while nothing records takes the output; the recording that starts then uses its microphone. */
	fake_audio_close(1);
	check_cap_gone();
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADSET, 20000));
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_NONE);
	CHECK_EQ_INT(fake_audio_open(1), 0);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(out, ACE_OUT_HEADPHONE);
	CHECK_EQ_INT(in, ACE_IN_HEADSET_MIC);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x10);

	fake_audio_close(1);
	fake_audio_close(0);
	check_cap_idle();
	check_idle_hw();
	down();
}

/* A headphone with no microphone leaves the recording on the built-in one. */
static void
test_jack_headphone_input(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;

	up();
	jack_event(1, TYPE_HEADPHONE, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADPHONE, 20000));
	CHECK_EQ_INT(fake_audio_open(1), 0);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(out, ACE_OUT_HEADPHONE);
	CHECK_EQ_INT(in, ACE_IN_INTERNAL_MIC);
	fake_audio_close(1);
	check_cap_idle();
	down();
}

/* The end of the type detect is no plug, and the detect is not run again for it. */
static void
test_jack_detect_done(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	unsigned commands;
	unsigned waited;

	up();
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADSET, 20000));
	CHECK_EQ_INT(fake_log_count("cs42l43: jack headset type 4\n"), 1);

	/* The codec reports the end of the detect it was asked for: the report is read and acknowledged, nothing more. */
	jack_event(1, TYPE_HEADSET, MSM_DETECT_DONE);
	for (waited = 0; waited < 100; waited++)
		usleep(1000);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack headset type 4\n"), 1);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(jack, ACE_JACK_HEADSET);
	CHECK_EQ_U32(byte_get(0x40), 0);

	/* A cause that is no jack cause changes nothing either. */
	commands = command_count();
	jack_event(1, TYPE_HEADSET, 0x00000001U);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack headset type 4\n"), 1);
	CHECK(command_count() > commands);
	down();
}

/*
 * A second report that comes right after the first was acknowledged, before
 * the worker saw the codec quiet, is served too: the plug is taken out.
 */
static void
test_jack_events_at_once(void)
{
	unsigned waited;

	up();
	pthread_mutex_lock(&world_mutex);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_TIP, 0x0CU);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_HS_STAT, TYPE_HEADPHONE);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_MSM_INT, MSM_PLUG);
	sdwmodel_peripheral_set_byte(&manager, 0, 0x40, 0x04);
	manager.peripheral[0].alert = 1;
	pthread_mutex_unlock(&world_mutex);
	link_kick();
	for (waited = 0; waited < 5000 && byte_get(0x40) != 0U; waited++)
		usleep(1000);
	CHECK_EQ_U32(byte_get(0x40), 0);
	CHECK(wait_jack_is(ACE_JACK_HEADPHONE, 5000));

	/* The codec never stopped asking as far as the worker knows. */
	jack_event(0, 0, MSM_UNPLUG);
	CHECK(wait_jack_is(ACE_JACK_NONE, 5000));
	down();
}

/* A jack that cannot be read leaves the route as it was, and is not read again until something changes. */
static void
test_jack_read_failure(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	unsigned waited;

	up();
	sim.hs_silent = 1;
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	for (waited = 0; waited < 20000 && fake_log_count("ace: jack read failed") == 0; waited++)
		usleep(1000);
	CHECK_EQ_INT(fake_log_count("ace: jack read failed: "), 1);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(jack, ACE_JACK_UNKNOWN);

	/* No try is made again by itself. */
	for (waited = 0; waited < 200; waited++)
		usleep(1000);
	CHECK_EQ_INT(fake_log_count("ace: jack read failed: "), 1);

	/* The next change is read, and works. */
	sim.hs_silent = 0;
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADSET, 20000));
	CHECK_EQ_INT(fake_log_count("ace: jack read failed: "), 1);
	down();
}

/* The jack is read again after a suspend and a resume, and the route follows. */
static void
test_jack_after_resume(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;

	up();
	CHECK_EQ_INT(fake_audio_open(1), 0);
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADSET, 20000));
	CHECK(wait_route_in(ACE_IN_HEADSET_MIC, 20000));

	/* The plug is taken out while the controller sleeps: nobody hears of it. */
	CHECK_EQ_INT(fake_pci_suspend(&pci), 0);
	pthread_mutex_lock(&world_mutex);
	sdwmodel_peripheral_set_word(&manager, 0, CODEC_TIP, 0);
	pthread_mutex_unlock(&world_mutex);
	fake_log_clear();
	CHECK_EQ_INT(fake_pci_resume(&pci), 0);
	CHECK(wait_log("ace: rebuild done in", 20000));
	CHECK(wait_state(ACE_STATE_READY, 20000));
	CHECK(wait_jack_is(ACE_JACK_NONE, 20000));
	CHECK(wait_route_in(ACE_IN_INTERNAL_MIC, 20000));
	route_get(&out, &in, &jack);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x12);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH2), 0x13);
	fake_audio_check_position(1);

	fake_audio_close(1);
	check_cap_idle();
	down();
}

/*
 * With a digital microphone on the PCH, a recording with no headset mic
 * takes no input from the codec, and a headset mic is routed as before.
 */
static void
test_pch_dmic(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	struct ace_controller *ctl;

	nhlt_dmic = 1;
	up();
	ctl = controller();
	CHECK_EQ_U32(ctl->pch_dmic, 1);
	CHECK_EQ_INT(fake_log_count("ace: internal mic is a PCH DMIC; not supported without the DSP\n"), 1);

	/* The recording runs and the codec's PDM input stays off. */
	CHECK_EQ_INT(fake_audio_open(1), 0);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(jack, ACE_JACK_NONE);
	CHECK_EQ_INT(in, ACE_IN_NONE);
	CHECK_EQ_INT(fake_log_count("cs42l43: internal mic on pdm 2\n"), 0);
	CHECK_EQ_U32(codec_word(CODEC_BLOCK_EN3) & 0x30U, 0);

	/* A headphone has no microphone: still no input. */
	jack_event(1, TYPE_HEADPHONE, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADPHONE, 20000));
	CHECK(wait_route_out(ACE_OUT_HEADPHONE, 20000));
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_NONE);

	/* Unplugged, then a headset: its own microphone is routed. */
	jack_event(0, 0, MSM_UNPLUG);
	CHECK(wait_jack_is(ACE_JACK_NONE, 20000));
	jack_event(1, TYPE_HEADSET, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADSET, 20000));
	CHECK(wait_route_in(ACE_IN_HEADSET_MIC, 20000));
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH1), 0x10);
	CHECK_EQ_U32(codec_word(CODEC_DP1_CH2), 0x10);
	CHECK_EQ_U32(codec_word(CODEC_BLOCK_EN3), 1);

	/* Taken out, the input goes off again, not back to the PDM input. */
	jack_event(0, 0, MSM_UNPLUG);
	CHECK(wait_jack_is(ACE_JACK_NONE, 20000));
	CHECK(wait_route_in(ACE_IN_NONE, 20000));
	CHECK_EQ_U32(codec_word(CODEC_BLOCK_EN3) & 0x30U, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: internal mic on pdm 2\n"), 0);

	fake_audio_close(1);
	check_cap_idle();
	down();
	nhlt_dmic = 0;
}

/* A PDM endpoint that plays is no microphone: the codec's input is used. */
static void
test_pch_dmic_render(void)
{
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	struct ace_controller *ctl;

	nhlt_dmic = 2;
	up();
	ctl = controller();
	CHECK_EQ_U32(ctl->pch_dmic, 0);
	CHECK_EQ_INT(fake_log_count("ace: nhlt ep 0 link 2 dev 1 dir 0 vbus 0\n"), 1);
	CHECK_EQ_INT(fake_log_count("ace: internal mic is a PCH DMIC; not supported without the DSP\n"), 0);
	CHECK_EQ_INT(fake_audio_open(1), 0);
	route_get(&out, &in, &jack);
	CHECK_EQ_INT(in, ACE_IN_INTERNAL_MIC);
	fake_audio_close(1);
	check_cap_idle();
	down();
	nhlt_dmic = 0;
}

/*
 * Switching routes on jack plug and unplug while no stream runs starts the
 * codec's clock for the amplifier transition and stops it again afterwards.
 */
static void
test_jack_route_idle(void)
{
	struct snapshot s;

	up();

	/* Initial route reaches the speaker with no clock reference left behind. */
	CHECK(wait_route_out(ACE_OUT_SPEAKER, 5000));
	CHECK_EQ_U32(codec_word(0x10124) & 3U, 3);
	snap(&s);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);

	/* Plugging a headphone switches the route while idle and stops the clock again. */
	jack_event(1, TYPE_HEADPHONE, MSM_PLUG);
	CHECK(wait_jack_is(ACE_JACK_HEADPHONE, 20000));
	CHECK(wait_route_out(ACE_OUT_HEADPHONE, 20000));
	CHECK_EQ_U32(codec_word(0x1011C) & 1U, 1);
	snap(&s);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);

	/* Unplugging returns to the speaker while idle and stops the clock again. */
	jack_event(0, 0, MSM_UNPLUG);
	CHECK(wait_jack_is(ACE_JACK_NONE, 20000));
	CHECK(wait_route_out(ACE_OUT_SPEAKER, 20000));
	CHECK_EQ_U32(codec_word(0x10124) & 3U, 3);
	snap(&s);
	CHECK_EQ_U32(s.pll_refs, 0);
	CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: clock put without a reference"), 0);

	down();
}

/* The codec's operations with one of them failing, and the calls made of them. */
static struct ace_codec_ops failing_ops;
static const struct ace_codec_ops *codec_ops;
static unsigned clock_gets;
static unsigned failed_writes;

static int
counting_clock_get(
	void *priv,
	const struct ace_cancel *cancel)
{
	A_ADD(clock_gets, 1);
	return codec_ops->clock_get(priv, cancel);
}

static int
failing_route_set(
	void *priv,
	enum ace_out out,
	enum ace_in in,
	const struct ace_cancel *cancel)
{
	(void)priv;
	(void)out;
	(void)in;
	(void)cancel;
	A_ADD(failed_writes, 1);
	return EIO;
}

static int
failing_volume_set(
	void *priv,
	const struct audio_volume *volume)
{
	(void)priv;
	(void)volume;
	A_ADD(failed_writes, 1);
	return EIO;
}

/* Makes the codec's route write fail, or else its volume write. */
static void
ops_fail(
	unsigned route)
{
	struct ace_controller *ctl;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	codec_ops = ctl->fn[0].ops;
	failing_ops = *codec_ops;
	failing_ops.clock_get = counting_clock_get;
	if (route != 0U)
		failing_ops.route_set = failing_route_set;
	else
		failing_ops.volume_set = failing_volume_set;
	ctl->fn[0].ops = &failing_ops;
	mutex_unlock(&ctl->ctl_mutex);
}

static void
ops_restore(void)
{
	struct ace_controller *ctl;

	ctl = controller();
	mutex_lock(&ctl->ctl_mutex);
	ctl->fn[0].ops = codec_ops;
	mutex_unlock(&ctl->ctl_mutex);
}

/*
 * A plug while nothing plays whose route write, or volume write, fails
 * leaves no reference on the codec's clock, which the write had taken.
 */
static void
test_jack_route_idle_failure(void)
{
	struct snapshot s;
	enum ace_out out;
	enum ace_in in;
	enum ace_jack jack;
	unsigned waited;
	unsigned route;

	up();
	CHECK(wait_route_out(ACE_OUT_SPEAKER, 5000));

	for (route = 0; route < 2U; route++) {
		A_SET(clock_gets, 0);
		A_SET(failed_writes, 0);
		ops_fail(route);
		jack_event(1, TYPE_HEADPHONE, MSM_PLUG);
		CHECK(wait_jack_is(ACE_JACK_HEADPHONE, 20000));
		for (waited = 0; waited < 20000 && A_GET(failed_writes) == 0; waited++)
			usleep(1000);
		CHECK(A_GET(failed_writes) != 0);

		/* The snapshot waits for the write to end under the controller's mutex. */
		snap(&s);
		CHECK(A_GET(clock_gets) != 0);
		CHECK_EQ_U32(s.pll_refs, 0);
		CHECK_EQ_U32(codec_word(0x14000) & 1U, 0);

		/* The route is held only when its own write worked. */
		route_get(&out, &in, &jack);
		CHECK_EQ_INT(out, route != 0U ? ACE_OUT_SPEAKER : ACE_OUT_HEADPHONE);

		ops_restore();
		jack_event(0, 0, MSM_UNPLUG);
		CHECK(wait_jack_is(ACE_JACK_NONE, 20000));
		CHECK(wait_route_out(ACE_OUT_SPEAKER, 20000));
	}

	CHECK_EQ_INT(fake_log_count("cs42l43: clock put without a reference"), 0);
	down();
}

/* The name of the entry point, which a test that includes this one replaces. */
#ifndef JACK_MAIN
#define JACK_MAIN main
#endif

int
JACK_MAIN(void)
{
	main_thread = pthread_self();
	fake_kern_reset();
	test_capture_lifecycle();
	test_capture_with_playback();
	test_capture_start_failure();
	test_capture_park();
	test_jack_route();
	test_jack_route_idle();
	test_jack_route_idle_failure();
	test_jack_headphone_input();
	test_jack_detect_done();
	test_jack_events_at_once();
	test_jack_read_failure();
	test_jack_after_resume();
	test_pch_dmic();
	test_pch_dmic_render();
	return fake_kern_finish() != 0;
}

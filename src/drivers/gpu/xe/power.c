/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A GT's frequency and sleep, which its GuC manages, and the device's
 * telemetry.
 *
 * The GuC picks the GT's frequency within a range and puts the GT to
 * sleep (the render C-states) when it idles.  After each load the driver
 * gives the GuC a shared data page and asks it to reset its management,
 * waits until the page says it runs, keeps the range within the fused
 * highest frequency, asks for the strategy that favors compute and the
 * base power profile, and hands the render C-states to the GuC.  The
 * power gating of the render and media units is the driver's own setting.
 * Before the GuC stops, the driver takes the C-states back.
 *
 * The telemetry (hw.gputelemetry) reads the frequency the primary GT runs
 * at, the frequency requested, the range, and the time the GTs slept,
 * which the driver counts past the hardware count's wrap.  The kernel
 * keeps a listed context for as long as it runs, so each started device
 * lists a small record that outlives it and is emptied when the device
 * goes.
 */

#include "xe.h"
#include "regs.h"
#include <kern/clock.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/sched.h>
#include <kern/sysctl.h>

#include <uapi/errno.h>
#include <uapi/sysctl.h>

/*
 * The record a device lists in hw.gputelemetry: the device while it is
 * there (NULL once it went), and the readers inside it.  The lock guards
 * both, and so does the last answer of the registers; the queue wakes a
 * device waiting for the readers to leave.  The record is never freed, as
 * the kernel's list keeps it.
 */
struct xe_telemetry {
	struct spinlock lock;
	struct wait_queue queue;
	struct xe_device *device;
	unsigned readers;

	/* What the last read of the GT's registers answered, which a read during a sleep gives again. */
	unsigned have_last;
	uint32_t last_valid;
	uint32_t last_cur_mhz;
	uint32_t last_req_mhz;
	uint32_t last_min_mhz;
	uint32_t last_max_mhz;
	uint64_t last_sleep_ns;
};

static int xe_power_wait_running(struct xe_gt *gt, unsigned timeout_ms);
static int xe_power_set(struct xe_gt *gt, unsigned parameter, uint32_t value);
static void xe_power_gating(struct xe_gt *gt);
static uint64_t xe_power_sleep_ns(struct xe_gt *gt);
static int xe_telemetry_read(void *context, struct gpu_telemetry_entry *entry);

/*
 * Starts a GT's frequency and sleep management through its GuC.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_pc.c
 * (xe_guc_pc_init(), xe_guc_pc_start(), pc_action_reset(),
 * wait_for_pc_state(), pc_init_freqs(), pc_adjust_freq_bounds(),
 * mtl_init_fused_rp_values(), mtl_update_rpa_value(), mtl_get_rpe_freq(),
 * pc_action_set_strategy(), xe_guc_pc_set_power_profile()),
 * drivers/gpu/drm/xe/xe_guc_rc.c (xe_guc_rc_enable()) and
 * drivers/gpu/drm/xe/xe_gt_idle.c (xe_gt_idle_enable_pg()).
 */
void
drv_xe_power_start(
	struct xe_gt *gt)
{
	struct xe_power *power;
	volatile uint32_t *data;
	uint32_t payload[3];
	uint32_t fused;
	uint32_t value;
	uint32_t frequency;
	uint32_t reply;
	int error;

	power = &gt->power;
	power->running = 0U;

	/* The sleep time counts from the first start on. */
	if (power->sleep_initialized == 0U) {
		spin_init(&power->sleep_lock, LOCK_RANK_DEVICE, "xe sleep");
		power->sleep_initialized = 1U;
	}

	/* The render and media units are power gated when idle. */
	xe_power_gating(gt);

	/* The fused highest and lowest frequencies, and the efficient ones, of the GT's kind. */
	if (gt->graphics != NULL) {
		fused = drv_xe_mmio_read32(&gt->mmio, XE_REG_GRAPHICS_FUSED_FREQUENCY);
		value = drv_xe_mmio_read32(&gt->mmio, XE_REG_GRAPHICS_EFFICIENT);
		frequency = drv_xe_mmio_read32(&gt->mmio, XE_REG_GRAPHICS_MOST_EFFICIENT);
	} else {
		fused = drv_xe_mmio_read32(&gt->mmio, XE_REG_MEDIA_FUSED_FREQUENCY);
		value = drv_xe_mmio_read32(&gt->mmio, XE_REG_MEDIA_EFFICIENT);
		frequency = drv_xe_mmio_read32(&gt->mmio, XE_REG_MEDIA_MOST_EFFICIENT);
	}

	power->highest_mhz = drv_xe_frequency_decode(fused & XE_FUSED_HIGHEST_MASK);
	power->lowest_mhz = drv_xe_frequency_decode((fused >> XE_FUSED_LOWEST_SHIFT) & XE_FUSED_LOWEST_MASK);
	power->efficient_mhz = drv_xe_frequency_decode(value & XE_FREQUENCY_FIELD_MASK);
	power->most_efficient_mhz = drv_xe_frequency_decode(frequency & XE_FREQUENCY_FIELD_MASK);

	/* The shared data page, made once and cleared at every start. */
	if (power->data.allocated == 0U) {
		error = drv_xe_object_create(gt->device, XE_POWER_DATA_BYTES, &power->data);
		if (error == 0)
			error = drv_xe_object_bind(gt->device, &power->data, gt->device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached);
		if (error != 0) {
			kern_logf("xe: %s GT: no page for the GuC's power management: %d\n", gt->name, error);
			return;
		}
	}

	data = power->data.buffer.address;
	kern_memset(power->data.buffer.address, 0, XE_POWER_DATA_BYTES);
	data[XE_POWER_DATA_SIZE / 4U] = XE_POWER_DATA_BYTES;

	/* Asks the GuC to reset its management on the page, and waits until it runs. */
	payload[0] = drv_xe_power_event(XE_POWER_EVENT_RESET, 2U);
	payload[1] = (uint32_t)power->data.ggtt_address;
	payload[2] = 0U;
	error = drv_xe_ct_post(gt, XE_GUC_ACTION_POWER, payload, 3U);
	if (error == 0) {
		error = xe_power_wait_running(gt, XE_POWER_START_MS);
		if (error != 0) {
			kern_logf("xe: %s GT: the GuC's power management is slow to start\n", gt->name);
			error = xe_power_wait_running(gt, XE_POWER_START_LONGEST_MS);
		}
	}

	if (error != 0) {
		kern_logf("xe: %s GT: the GuC's power management did not start (%d); the GT keeps the firmware's frequency\n",
		    gt->name,
		    error);
		return;
	}

	/* Has the GuC write its task state, including the range it keeps, into the page. */
	payload[0] = drv_xe_power_event(XE_POWER_EVENT_QUERY, 2U);
	payload[1] = (uint32_t)power->data.ggtt_address;
	payload[2] = 0U;
	error = drv_xe_ct_request(gt, XE_GUC_ACTION_POWER, payload, 3U, &reply);
	if (error == 0) {
		frequency = data[XE_POWER_DATA_FREQUENCY / 4U];
		power->max_mhz = drv_xe_frequency_decode((frequency >> XE_POWER_MAX_SHIFT) & XE_POWER_FREQUENCY_MASK);
		power->min_mhz = drv_xe_frequency_decode((frequency >> XE_POWER_MIN_SHIFT) & XE_POWER_FREQUENCY_MASK);
	}

	/*
	 * The GuC's default highest frequency may be past the fused one,
	 * which only overclocking reaches, and so may its lowest: both stay
	 * within the fused highest.
	 */
	if (error == 0 && power->max_mhz > power->highest_mhz) {
		error = xe_power_set(gt, XE_POWER_PARAM_MAX_MHZ, power->highest_mhz);
		power->max_mhz = power->highest_mhz;
	}

	if (error == 0 && power->min_mhz > power->highest_mhz) {
		error = xe_power_set(gt, XE_POWER_PARAM_MIN_MHZ, power->highest_mhz);
		power->min_mhz = power->highest_mhz;
	}

	/* The strategy that favors compute, and the base power profile. */
	if (error == 0)
		error = xe_power_set(gt, XE_POWER_PARAM_STRATEGIES, XE_POWER_STRATEGY_COMPUTE);
	if (error == 0)
		error = xe_power_set(gt, XE_POWER_PARAM_PROFILE, XE_POWER_PROFILE_BASE);

	/* The render C-states go to the GuC. */
	if (error == 0) {
		payload[0] = XE_RENDER_SLEEP_FIRMWARE;
		error = drv_xe_ct_post(gt, XE_GUC_ACTION_RENDER_SLEEP, payload, 1U);
	}

	if (error != 0) {
		kern_logf("xe: %s GT: the GuC's power management was not set up: %d\n", gt->name, error);
		return;
	}

	power->running = 1U;
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: %s GT: frequency %u-%u MHz (fused %u-%u, efficient %u), managed by the GuC\n",
			gt->name,
			(unsigned)power->min_mhz,
			(unsigned)power->max_mhz,
			(unsigned)power->lowest_mhz,
			(unsigned)power->highest_mhz,
			(unsigned)power->efficient_mhz);
}

/*
 * Takes the render C-states back from a GT's GuC and turns them off.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_rc.c
 * (xe_guc_rc_disable()) and drivers/gpu/drm/xe/xe_gt_idle.c
 * (xe_gt_idle_disable_c6()).
 */
void
drv_xe_power_stop(
	struct xe_gt *gt)
{
	uint32_t payload[1];
	int error;

	/* A GuC that manages nothing has nothing to give back. */
	if (gt->power.running == 0U)
		return;

	gt->power.running = 0U;

	/* Takes the C-states back; a GuC that does not take the message is reset anyway. */
	payload[0] = XE_RENDER_SLEEP_HOST;
	(void)drv_xe_ct_post(gt, XE_GUC_ACTION_RENDER_SLEEP, payload, 1U);

	/* Turns the C-states off, with the GT awake. */
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error != 0)
		return;

	drv_xe_mmio_write32(&gt->mmio, XE_REG_RENDER_SLEEP_CONTROL, 0U);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_RENDER_SLEEP_STATE, 0U);
	drv_xe_gt_sleep(gt, XE_WAKE_GT);
}

/*
 * Gives a GT's power management data back; its GuC must be stopped.
 */
void
drv_xe_power_fini(
	struct xe_gt *gt)
{
	/* The page goes with its GGTT range. */
	drv_xe_object_destroy(gt->device, &gt->power.data);
	gt->power.running = 0U;
}

/*
 * Lists a started device in hw.gputelemetry, once.
 */
void
drv_xe_telemetry_register(
	struct xe_device *device)
{
	struct xe_telemetry *telemetry;
	int error;

	/* A device listed by an earlier start stays listed. */
	if (device->telemetry != NULL)
		return;

	/* The record the kernel's list keeps, never freed. */
	telemetry = kern_malloc(sizeof(*telemetry));
	if (telemetry == NULL)
		return;

	kern_memset(telemetry, 0, sizeof(*telemetry));
	spin_init(&telemetry->lock, LOCK_RANK_DEVICE, "xe telemetry");
	waitq_init(&telemetry->queue, "xe telemetry");
	telemetry->device = device;

	/* A full list leaves the device out; the record is still the device's. */
	error = kern_gpu_telemetry_register("xe", xe_telemetry_read, telemetry);
	if (error != 0)
		kern_logf("xe: device 8086:%04x is not in the GPU telemetry: %d\n", (unsigned)device->product, error);

	device->telemetry = telemetry;
}

/*
 * Takes a device out of hw.gputelemetry: its record is emptied once no
 * reader is inside it.
 */
void
drv_xe_telemetry_unregister(
	struct xe_device *device)
{
	struct xe_telemetry *telemetry;
	uint64_t observed;
	unsigned long enabled;

	telemetry = device->telemetry;

	/* A device never listed has no record. */
	if (telemetry == NULL)
		return;

	/* Empties the record and waits for the readers inside it. */
	enabled = spin_lock_irqsave(&telemetry->lock);

	telemetry->device = NULL;
	while (telemetry->readers != 0U) {
		observed = waitq_sequence(&telemetry->queue);
		(void)waitq_sleep(&telemetry->queue, &telemetry->lock, observed, 0U, 0U);
	}

	spin_unlock_irqrestore(&telemetry->lock, enabled);

	device->telemetry = NULL;
}

/*
 * Waits until the GuC's shared page says its management runs, sleeping a
 * growing time between looks.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_pc.c
 * (wait_for_pc_state()).
 */
static int
xe_power_wait_running(
	struct xe_gt *gt,
	unsigned timeout_ms)
{
	volatile uint32_t *data;
	unsigned slept_us;
	unsigned wait_us;
	unsigned timeout_us;

	data = gt->power.data.buffer.address;
	timeout_us = timeout_ms * 1000U;

	/* Looks, then sleeps twice as long as before, up to the bound. */
	wait_us = 10U;
	for (slept_us = 0U; slept_us < timeout_us; slept_us += wait_us) {
		if (data[XE_POWER_DATA_STATE / 4U] == XE_POWER_STATE_RUNNING)
			return 0;

		if (slept_us + wait_us * 2U > timeout_us)
			wait_us = timeout_us - slept_us;

		kern_usleep_range(wait_us, wait_us * 2U);
		wait_us *= 2U;
	}

	/* The management did not run in time. */
	return ETIMEDOUT;
}

/*
 * Sets one parameter of the GuC's power management.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_pc.c
 * (pc_action_set_param()).
 */
static int
xe_power_set(
	struct xe_gt *gt,
	unsigned parameter,
	uint32_t value)
{
	uint32_t payload[3];
	int error;

	/* The event, the parameter and its value, posted. */
	payload[0] = drv_xe_power_event(XE_POWER_EVENT_SET, 2U);
	payload[1] = parameter;
	payload[2] = value;
	error = drv_xe_ct_post(gt, XE_GUC_ACTION_POWER, payload, 3U);
	if (error != 0) {
		kern_logf("xe: %s GT: power parameter %u = %u was not sent: %d\n", gt->name, parameter, (unsigned)value, error);
		return error;
	}

	/* Succeeded: the GuC has the parameter. */
	return 0;
}

/*
 * Gates the power of the GT's idle units: the render unit on the primary
 * GT, and on the media GT the media unit and both units of each video
 * decoder it has.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt_idle.c
 * (xe_gt_idle_enable_pg(); the GuC sets the hysteresis when it manages
 * the power).
 */
static void
xe_power_gating(
	struct xe_gt *gt)
{
	uint32_t gating;
	unsigned decoder;
	int error;

	/* The render unit, and the media unit where the GT has a video engine. */
	gating = 0U;
	if (gt->graphics != NULL)
		gating |= XE_POWER_GATING_RENDER;

	if ((gt->engine_mask & (((((uint64_t)1) << (XE_ENGINE_VIDEO_COUNT + XE_ENGINE_ENHANCE_COUNT)) - 1U) << XE_ENGINE_VIDEO0)) != 0U)
		gating |= XE_POWER_GATING_MEDIA;

	/* Both units of each video decoder the GT has. */
	for (decoder = 0U; decoder < XE_ENGINE_VIDEO_COUNT; decoder++) {
		if ((gt->engine_mask & XE_ENGINE_BIT(XE_ENGINE_VIDEO0 + decoder)) != 0U)
			gating |= XE_POWER_GATING_DECODER_UNITS << (XE_POWER_GATING_DECODER_SHIFT + 2U * decoder);
	}

	/* Writes the enables with the GT awake. */
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error != 0)
		return;

	drv_xe_mmio_write32(&gt->mmio, XE_REG_POWER_GATING, gating);
	drv_xe_gt_sleep(gt, XE_WAKE_GT);
}

/*
 * Reads the time a GT slept in nanoseconds: the hardware's count since its
 * last read, added to the count kept, so the count's wrap is not lost
 * while it is read more often than it wraps (about 92 minutes).
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt_idle.c
 * (get_residency_ms()).
 */
static uint64_t
xe_power_sleep_ns(
	struct xe_gt *gt)
{
	struct xe_power *power;
	uint32_t raw;
	uint32_t delta;
	uint64_t total;
	unsigned long enabled;

	power = &gt->power;

	/* The graphics GT's render sleep, or the media GT's media sleep. */
	if (gt->graphics != NULL) {
		raw = drv_xe_mmio_read32(&gt->mmio, XE_REG_GRAPHICS_SLEEP_TIME);
	} else {
		raw = drv_xe_mmio_read32(&gt->mmio, XE_REG_MEDIA_SLEEP_TIME);
	}

	/* Adds what the count grew since the last read, its wrap included. */
	enabled = spin_lock_irqsave(&power->sleep_lock);

	delta = raw - power->sleep_raw;
	power->sleep_raw = raw;
	power->sleep_ns += (uint64_t)delta * XE_SLEEP_TIME_UNIT_NS;
	total = power->sleep_ns;

	spin_unlock_irqrestore(&power->sleep_lock, enabled);

	/* The time slept so far. */
	return total;
}

/*
 * Fills a device's hw.gputelemetry entry: the frequency the primary GT
 * runs at (0 while it sleeps) and the one requested, the range the GuC
 * keeps it in, and the time the primary GT slept.  Returns ENODEV for a
 * device that went.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_pc.c
 * (xe_guc_pc_get_act_freq(), get_cur_freq(), xe_guc_pc_rc6_residency()).
 */
static int
xe_telemetry_read(
	void *context,
	struct gpu_telemetry_entry *entry)
{
	struct xe_telemetry *telemetry;
	struct xe_device *device;
	struct xe_gt *gt;
	uint32_t now;
	uint32_t request;
	unsigned long enabled;
	int awake;
	int error;

	telemetry = context;

	/* Enters the record while it names a device. */
	enabled = spin_lock_irqsave(&telemetry->lock);

	device = telemetry->device;
	if (device != NULL)
		telemetry->readers++;

	spin_unlock_irqrestore(&telemetry->lock, enabled);

	/* A device that went is left out. */
	if (device == NULL)
		return ENODEV;

	gt = &device->gts[XE_GT_PRIMARY];

	/*
	 * A read does not wake a sleeping device: it takes a user only when
	 * the device is awake and managed, and otherwise the last answer
	 * stands.  That covers the runtime sleep, a system sleep, and the
	 * time before the start enables the runtime power management.
	 */
	awake = drv_xe_rpm_get_if_active(&device->rpm);

	/* A device with no registers to read: the last answer stands. */
	if (awake == 0 || device->suspended != 0U) {
		/* The user taken is given back before the record is left, which lets the device go. */
		if (awake != 0)
			drv_xe_rpm_put(&device->rpm);

		enabled = spin_lock_irqsave(&telemetry->lock);

		if (telemetry->have_last != 0U) {
			entry->cur_mhz = telemetry->last_cur_mhz;
			entry->req_mhz = telemetry->last_req_mhz;
			entry->min_mhz = telemetry->last_min_mhz;
			entry->max_mhz = telemetry->last_max_mhz;
			entry->sleep_ns = telemetry->last_sleep_ns;
			entry->valid |= telemetry->last_valid;
		}

		telemetry->readers--;
		waitq_wake_all(&telemetry->queue);

		spin_unlock_irqrestore(&telemetry->lock, enabled);

		/* Succeeded: the entry is filled. */
		return 0;
	}

	/* The frequencies and the sleep, once the GuC manages them. */
	if (gt->power.running != 0U) {
		now = drv_xe_mmio_read32(&gt->mmio, XE_REG_FREQUENCY_NOW);
		entry->cur_mhz = drv_xe_frequency_decode(now & XE_FREQUENCY_FIELD_MASK);
		entry->min_mhz = gt->power.min_mhz;
		entry->max_mhz = gt->power.max_mhz;
		entry->sleep_ns = xe_power_sleep_ns(gt);
		entry->valid |= GPU_TELEMETRY_CUR_MHZ | GPU_TELEMETRY_RANGE_MHZ | GPU_TELEMETRY_SLEEP;

		/* The request register answers only with the GT awake, which ends its sleep for the moment. */
		error = drv_xe_gt_wake(gt, XE_WAKE_GT);
		if (error == 0) {
			request = drv_xe_mmio_read32(&gt->mmio, XE_REG_FREQUENCY_REQUEST);
			drv_xe_gt_sleep(gt, XE_WAKE_GT);
			entry->req_mhz = drv_xe_frequency_decode(request >> XE_FREQUENCY_REQUEST_SHIFT);
			entry->valid |= GPU_TELEMETRY_REQ_MHZ;
		}
	}

	/* The registers are not read again; the user taken is given back before the record is left, which lets the device go. */
	drv_xe_rpm_put(&device->rpm);

	/* Keeps the answer for a read during a sleep, and leaves the record, waking a device that waits to go. */
	enabled = spin_lock_irqsave(&telemetry->lock);

	if (gt->power.running != 0U) {
		telemetry->have_last = 1U;
		telemetry->last_valid = entry->valid & (GPU_TELEMETRY_CUR_MHZ | GPU_TELEMETRY_RANGE_MHZ | GPU_TELEMETRY_SLEEP | GPU_TELEMETRY_REQ_MHZ);
		telemetry->last_cur_mhz = entry->cur_mhz;
		telemetry->last_req_mhz = entry->req_mhz;
		telemetry->last_min_mhz = entry->min_mhz;
		telemetry->last_max_mhz = entry->max_mhz;
		telemetry->last_sleep_ns = entry->sleep_ns;
	}

	telemetry->readers--;
	waitq_wake_all(&telemetry->queue);

	spin_unlock_irqrestore(&telemetry->lock, enabled);

	/* Succeeded: the entry is filled. */
	return 0;
}

/*
 * ==== The sleep ====
 */

/*
 * Forgets the raw sleep count the residency was last read from: the
 * hardware's count starts again after a sleep, so the next read counts
 * what it holds from zero.  The nanoseconds counted so far stay.
 */
void
drv_xe_power_forget_residency(
	struct xe_gt *gt)
{
	struct xe_power *power;
	unsigned long enabled;

	power = &gt->power;

	/* A GT whose sleep was never counted has no count to forget. */
	if (power->sleep_initialized == 0U)
		return;

	enabled = spin_lock_irqsave(&power->sleep_lock);

	power->sleep_raw = 0U;

	spin_unlock_irqrestore(&power->sleep_lock, enabled);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The engines of a GT, set up for submission through the GuC, and the
 * golden context image of each engine class.
 *
 * Each engine gets a hardware status page and its mode for the GuC before
 * the GuC's load; the registers the driver sets on it are also the ones
 * the GuC saves and restores around a reset of the engine, listed in the
 * ADS.  After the load the GT runs its first job (a word stored by a copy
 * engine, to show that the GuC schedules work before anything larger
 * depends on it), then records the golden image of each class: a context
 * made from nothing runs the class's setup, a second context runs after
 * it so the engine saves the first one's state, and the first context's
 * image is kept.  Every later context of the class starts from that image,
 * and the GuC restores an engine's state from it after a reset.  The
 * images are recorded once; a later load only copies them into the new
 * ADS.
 *
 * The IP's workaround and tuning settings (platform.h) are written here
 * too: the GT's own before its engines, each engine's with the engine's
 * other registers (and listed with them for the GuC), and the context
 * settings in the golden image's setup, so every context starts with
 * them.
 */

#include "xe.h"
#include "regs.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>

#include <uapi/errno.h>

/*
 * How long the GT's first job and each golden recording job may take.
 *
 * Value referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt.c
 * (emit_nop_job(), emit_wa_job(): a wait of HZ).
 */
#define XE_ENGINE_JOB_TIMEOUT_MS	1000U

/* The word the GT's first job stores, which nothing else writes. */
#define XE_ENGINE_FIRST_JOB_VALUE	0x7a5e0001U

static unsigned xe_engine_guc_class(unsigned hw_class);
static enum xe_wake_domain xe_engine_domain(const struct xe_engine_info *info);
static int xe_engine_sets_default_control(const struct xe_gt *gt);
static void xe_engine_list_registers(struct xe_engine *engine, unsigned unit_mode);
static void xe_engine_list_settings(struct xe_engine *engine, enum xe_setting_place place, unsigned unit_mode);
static void xe_engine_add_register(struct xe_engine *engine, uint32_t offset, uint32_t flags);
static const struct xe_register_setting *xe_engine_settings(const struct xe_gt *gt, unsigned *count);
static int xe_engine_apply_gt_settings(struct xe_gt *gt);
static int xe_engine_apply_settings(struct xe_engine *engine, enum xe_setting_place place, unsigned unit_mode);
static int xe_engine_program(struct xe_engine *engine, unsigned unit_mode);
static void xe_engine_adjust_idle_delay(struct xe_engine *engine);
static int xe_engine_first_job(struct xe_gt *gt);
static int xe_engine_record_class(struct xe_gt *gt, struct xe_engine *engine);
static int xe_engine_run(struct xe_engine *engine, struct xe_context *context, const uint32_t *words, unsigned count);
static int xe_engine_setup_commands(struct xe_engine *engine, uint32_t *words, unsigned capacity, unsigned *count);

/*
 * Lists a GT's engines, gives each its status page and works out its
 * register list.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine.c
 * (hw_engine_init_early(), hw_engine_init(),
 * hw_engine_setup_logical_mapping()) and drivers/gpu/drm/xe/xe_guc_ads.c
 * (guc_mmio_regset_write(): the render reset domain's engine).
 */
int
drv_xe_engines_init(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	struct xe_engine *engine;
	const struct xe_engine_info *info;
	unsigned logical[XE_HW_CLASS_COUNT];
	unsigned number;
	unsigned hw_class;
	unsigned unit_mode;
	int error;

	submission = &gt->submission;

	/* Engines listed by an earlier start are kept. */
	if (submission->engine_count != 0U)
		return 0;

	/* Each class's logical instances count from 0. */
	for (hw_class = 0U; hw_class < XE_HW_CLASS_COUNT; hw_class++)
		logical[hw_class] = 0U;

	/*
	 * Lists every engine the fuses left, in platform.h's order (by class
	 * and instance), but the security engine, whose firmware is not
	 * loaded.  The first render or compute engine holds the render reset
	 * domain's unit mode in its list.
	 */
	unit_mode = 1U;
	for (number = 0U; number < XE_ENGINE_COUNT; number++) {
		if ((gt->engine_mask & XE_ENGINE_BIT(number)) == 0U || number == XE_ENGINE_SECURITY0)
			continue;

		info = drv_xe_platform_engine(number);
		engine = &submission->engines[submission->engine_count];
		kern_memset(engine, 0, sizeof(*engine));
		engine->gt = gt;
		engine->number = number;
		engine->info = info;
		engine->guc_class = xe_engine_guc_class(info->hw_class);
		engine->logical = logical[info->hw_class]++;
		engine->domain = xe_engine_domain(info);

		/* The engine's hardware status page, which the GuC and the engine write. */
		error = drv_xe_object_create(gt->device, XE_LRC_STATUS_BYTES, &engine->status);
		if (error != 0)
			return error;

		submission->engine_count++;
		error = drv_xe_object_bind(gt->device, &engine->status, gt->device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached);
		if (error != 0)
			return error;

		/* The registers the GuC saves and restores around the engine's reset. */
		if (info->hw_class == XE_HW_CLASS_RENDER || info->hw_class == XE_HW_CLASS_COMPUTE) {
			xe_engine_list_registers(engine, unit_mode);
			unit_mode = 0U;
		} else {
			xe_engine_list_registers(engine, 0U);
		}
	}

	/* Succeeded: the GT's engines are listed. */
	return 0;
}

/*
 * Writes the GT's own settings, then sets each engine of the GT up for
 * submission through the GuC.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt.c
 * (the GT's save-restore list applied before the engines) and
 * drivers/gpu/drm/xe/xe_hw_engine.c (hw_engine_init(),
 * xe_hw_engine_enable_ring(), hw_engine_setup_default_state()).
 */
int
drv_xe_engines_start(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	unsigned index;
	unsigned unit_mode;
	int error;

	submission = &gt->submission;

	/* The GT's own workaround and tuning settings. */
	error = xe_engine_apply_gt_settings(gt);
	if (error != 0)
		return error;

	/* Programs each engine; the first render or compute engine also turns the compute engines on. */
	unit_mode = 1U;
	for (index = 0U; index < submission->engine_count; index++) {
		if (submission->engines[index].info->hw_class == XE_HW_CLASS_RENDER ||
		    submission->engines[index].info->hw_class == XE_HW_CLASS_COMPUTE) {
			error = xe_engine_program(&submission->engines[index], unit_mode);
			unit_mode = 0U;
		} else {
			error = xe_engine_program(&submission->engines[index], 0U);
		}

		if (error != 0)
			return error;
	}

	/* Succeeded: every engine runs from its status page in the GuC's mode. */
	return 0;
}

/*
 * Gives a GT's engines' status pages and golden images back.
 */
void
drv_xe_engines_fini(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	unsigned index;

	submission = &gt->submission;

	/* Each engine's status page goes with its GGTT range. */
	for (index = 0U; index < submission->engine_count; index++)
		drv_xe_object_destroy(gt->device, &submission->engines[index].status);

	submission->engine_count = 0U;

	/* The golden images are the driver's own copies. */
	for (index = 0U; index < XE_HW_CLASS_COUNT; index++) {
		if (submission->golden[index] != NULL)
			kern_free(submission->golden[index]);

		submission->golden[index] = NULL;
	}
}

/*
 * Finds a GT's engine by hardware class and instance.
 */
struct xe_engine *
drv_xe_engine_find(
	struct xe_gt *gt,
	unsigned hw_class,
	unsigned instance)
{
	struct xe_engine *engine;
	unsigned index;

	/* Looks through the GT's engines. */
	for (index = 0U; index < gt->submission.engine_count; index++) {
		engine = &gt->submission.engines[index];
		if (engine->info->hw_class == hw_class && engine->info->instance == instance)
			return engine;
	}

	/* The GT has no such engine. */
	return NULL;
}

/*
 * Runs a GT's first job and records the golden image of each engine class,
 * then copies the images into the ADS.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc.c
 * (xe_uc_load_hw(): the golden images after the transport and before
 * xe_guc_post_load_init()) and drivers/gpu/drm/xe/xe_gt.c
 * (xe_gt_record_default_lrcs()).
 */
int
drv_xe_engines_record_golden(
	struct xe_gt *gt)
{
	struct xe_submission *submission;
	struct xe_engine *engine;
	unsigned index;
	int error;

	submission = &gt->submission;

	/* The first job shows the GuC schedules work, on a GT with a copy engine. */
	error = xe_engine_first_job(gt);
	if (error != 0)
		return error;

	/* Records each class's image once, on the class's first engine. */
	for (index = 0U; index < submission->engine_count; index++) {
		engine = &submission->engines[index];
		if (submission->golden[engine->info->hw_class] != NULL)
			continue;

		error = xe_engine_record_class(gt, engine);
		if (error != 0) {
			kern_logf("xe: %s GT: the golden image of %s could not be recorded: %d\n",
			    gt->name,
			    engine->info->name,
			    error);
			return error;
		}
	}

	/* The ADS takes the images, which the GuC restores engines from. */
	drv_xe_guc_golden_install(gt);

	/* Succeeded: every class has its golden image in the ADS. */
	return 0;
}

/*
 * Reports a hardware class's GuC class.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (xe_engine_class_to_guc_class()).
 */
static unsigned
xe_engine_guc_class(
	unsigned hw_class)
{
	/* The classes are numbered differently; the security engine is the GuC's other class. */
	switch (hw_class) {
	case XE_HW_CLASS_RENDER:
		/* The render engine. */
		return XE_GUC_CLASS_RENDER;
	case XE_HW_CLASS_VIDEO:
		/* The video decoders. */
		return XE_GUC_CLASS_VIDEO;
	case XE_HW_CLASS_ENHANCE:
		/* The video enhancement engines. */
		return XE_GUC_CLASS_ENHANCE;
	case XE_HW_CLASS_COPY:
		/* The copy engines. */
		return XE_GUC_CLASS_COPY;
	case XE_HW_CLASS_COMPUTE:
		/* The compute engines. */
		return XE_GUC_CLASS_COMPUTE;
	default:
		/* The security engine. */
		return XE_GUC_CLASS_SECURITY;
	}
}

/*
 * Reports the wake domain an engine's registers live in: the render
 * domain for the render, copy and compute engines, each video engine's
 * own otherwise.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine.c
 * (engine_infos[]: domain).
 */
static enum xe_wake_domain
xe_engine_domain(
	const struct xe_engine_info *info)
{
	/* Each media engine has a domain of its own; the rest share the render domain. */
	switch (info->hw_class) {
	case XE_HW_CLASS_VIDEO:
		/* The decoder's own domain. */
		return (enum xe_wake_domain)(XE_WAKE_VIDEO0 + info->instance);
	case XE_HW_CLASS_ENHANCE:
		/* The enhancement engine's own domain. */
		return (enum xe_wake_domain)(XE_WAKE_ENHANCE0 + info->instance);
	case XE_HW_CLASS_OTHER:
		/* The security engine's domain. */
		return XE_WAKE_SECURITY;
	default:
		/* The render domain. */
		return XE_WAKE_RENDER;
	}
}

/*
 * Reports whether a GT's engines take the default object control of
 * commands that name none: the primary GT's always, the media GT's when
 * the primary GT's IP writes it on every engine.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_hw_engine.c
 * lines 411 to 419 (hw_engine_setup_default_state(): RING_CMD_CCTL on
 * every engine).
 */
static int
xe_engine_sets_default_control(
	const struct xe_gt *gt)
{
	if (gt->graphics != NULL)
		return 1;
	if (gt->device->gts[XE_GT_PRIMARY].graphics->cmd_cctl_all_engines != 0U)
		return 1;
	return 0;
}

/*
 * Works out an engine's register list: the default controls the driver
 * sets on the engines that take them, then the mode, the status page and the
 * interrupt mask of every engine, the unit mode on the render reset
 * domain's engine, and the idle delay where the IP needs it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (guc_mmio_regset_write(): the engine's saved and restored registers,
 * then RING_MODE, RING_HWS_PGA, RING_IMR, RCU_MODE and RING_IDLEDLY).
 */
static void
xe_engine_list_registers(
	struct xe_engine *engine,
	unsigned unit_mode)
{
	struct xe_gt *gt;
	uint32_t base;
	unsigned idle_delay;

	gt = engine->gt;
	base = engine->info->mmio_base;

	/* The controls the driver sets on the engines that take them. */
	engine->register_count = 0U;
	if (xe_engine_sets_default_control(gt) != 0)
		xe_engine_add_register(engine, base + XE_ENGINE_DEFAULT_CONTROL, XE_ADS_REGISTER_MASKED);
	if (gt->graphics != NULL && gt->graphics->priority_memory_read != 0U)
		xe_engine_add_register(engine, base + XE_ENGINE_STREAMER_CHICKEN, XE_ADS_REGISTER_MASKED);

	/* The IP's settings of the engine, and of the render reset domain on its first engine. */
	xe_engine_list_settings(engine, XE_SETTING_ENGINE, unit_mode);
	xe_engine_list_settings(engine, XE_SETTING_RESET_DOMAIN, unit_mode);

	/* Every engine's mode, status page and interrupt mask. */
	xe_engine_add_register(engine, base + XE_ENGINE_MODE, XE_ADS_REGISTER_MASKED);
	xe_engine_add_register(engine, base + XE_ENGINE_STATUS_PAGE, 0U);
	xe_engine_add_register(engine, base + XE_ENGINE_INTERRUPT_MASK, 0U);

	/* The unit mode on the engine of the render reset domain. */
	if (unit_mode != 0U)
		xe_engine_add_register(engine, XE_REG_RENDER_UNIT_MODE, XE_ADS_REGISTER_MASKED);

	/* The idle delay, where the IP needs it kept across a reset. */
	idle_delay = 0U;
	if (gt->graphics != NULL)
		idle_delay = gt->graphics->save_idle_delay;
	if (gt->media != NULL)
		idle_delay = gt->media->save_idle_delay;
	if (idle_delay != 0U)
		xe_engine_add_register(engine, base + XE_ENGINE_IDLE_DELAY, 0U);
}

/*
 * Lists the registers of one place of the IP's settings in an engine's
 * register list: masked ones as masked, and replicated ones with the
 * steering target the GuC reads them through.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (guc_mmio_regset_write_one(): the steering of a replicated register).
 */
static void
xe_engine_list_settings(
	struct xe_engine *engine,
	enum xe_setting_place place,
	unsigned unit_mode)
{
	const struct xe_register_setting *table;
	struct xe_register_value values[XE_SETTINGS_PER_ENGINE];
	unsigned table_count;
	unsigned count;
	unsigned index;
	unsigned group;
	unsigned instance;
	unsigned steered;
	uint32_t flags;

	/* Gathers the place's registers for the engine; the tables fit the room (the host test checks). */
	table = xe_engine_settings(engine->gt, &table_count);
	count = drv_xe_platform_gather_settings(table, table_count, place, engine->info, unit_mode, values, XE_SETTINGS_PER_ENGINE);
	if (count > XE_SETTINGS_PER_ENGINE)
		count = XE_SETTINGS_PER_ENGINE;

	/* Lists each register with its flags. */
	for (index = 0U; index < count; index++) {
		flags = 0U;
		if ((values[index].flags & XE_SETTING_MASKED) != 0U)
			flags |= XE_ADS_REGISTER_MASKED;

		/* A replicated register is read through its steering target. */
		steered = drv_xe_gt_steering_target(engine->gt, values[index].offset, &group, &instance);
		if (steered != 0U) {
			flags |= XE_ADS_REGISTER_STEERED;
			flags |= (group & XE_ADS_REGISTER_GROUP_MASK) << XE_ADS_REGISTER_GROUP_SHIFT;
			flags |= (instance & XE_ADS_REGISTER_INSTANCE_MASK) << XE_ADS_REGISTER_INSTANCE_SHIFT;
		}

		xe_engine_add_register(engine, values[index].offset, flags);
	}
}

/*
 * Adds one register to an engine's register list, once: a register listed
 * before keeps its first entry.  The list has room for every register the
 * driver lists.
 */
static void
xe_engine_add_register(
	struct xe_engine *engine,
	uint32_t offset,
	uint32_t flags)
{
	unsigned index;

	/* A register already listed is not listed again. */
	for (index = 0U; index < engine->register_count; index++) {
		if (engine->registers[index].offset == offset)
			return;
	}

	/* The list never grows past its room: the driver lists at most 16 registers on an engine. */
	if (engine->register_count >= XE_ADS_REGISTERS_PER_ENGINE)
		return;

	engine->registers[engine->register_count].offset = offset;
	engine->registers[engine->register_count].flags = flags;
	engine->register_count++;
}

/* Reports the settings table of a GT's IP and the number of its settings. */
static const struct xe_register_setting *
xe_engine_settings(
	const struct xe_gt *gt,
	unsigned *count)
{
	/* The primary GT's settings are its graphics IP's, the media GT's its media IP's. */
	if (gt->graphics != NULL) {
		*count = gt->graphics->setting_count;
		return gt->graphics->settings;
	}

	*count = gt->media->setting_count;
	return gt->media->settings;
}

/*
 * Writes the GT's own settings (those not on an engine's registers), with
 * the GT's domains awake: the render domain too on the primary GT.
 */
static int
xe_engine_apply_gt_settings(
	struct xe_gt *gt)
{
	const struct xe_register_setting *table;
	struct xe_register_value values[XE_SETTINGS_PER_ENGINE];
	unsigned table_count;
	unsigned count;
	unsigned index;
	int error;

	/* Gathers the GT's registers; the tables fit the room (the host test checks). */
	table = xe_engine_settings(gt, &table_count);
	count = drv_xe_platform_gather_settings(table, table_count, XE_SETTING_GT, NULL, 0U, values, XE_SETTINGS_PER_ENGINE);
	if (count > XE_SETTINGS_PER_ENGINE)
		count = XE_SETTINGS_PER_ENGINE;

	/* A GT without settings of its own has nothing to wake. */
	if (count == 0U)
		return 0;

	/* The primary GT's caches answer in the render domain as well. */
	if (gt->graphics != NULL) {
		error = drv_xe_gt_wake(gt, XE_WAKE_RENDER);
		if (error != 0)
			return error;
	}

	/* Writes each register. */
	error = 0;
	for (index = 0U; index < count; index++) {
		error = drv_xe_gt_write_setting(gt, &values[index]);
		if (error != 0)
			break;
	}

	if (gt->graphics != NULL)
		drv_xe_gt_sleep(gt, XE_WAKE_RENDER);

	if (error != 0) {
		kern_logf("xe: %s GT: its settings were not written: %d\n", gt->name, error);
		return error;
	}

	/* Succeeded: the GT holds its settings. */
	return 0;
}

/*
 * Writes the registers of one place of the IP's settings on an engine,
 * whose domain is awake.
 */
static int
xe_engine_apply_settings(
	struct xe_engine *engine,
	enum xe_setting_place place,
	unsigned unit_mode)
{
	const struct xe_register_setting *table;
	struct xe_register_value values[XE_SETTINGS_PER_ENGINE];
	unsigned table_count;
	unsigned count;
	unsigned index;
	int error;

	/* Gathers the place's registers for the engine; the tables fit the room (the host test checks). */
	table = xe_engine_settings(engine->gt, &table_count);
	count = drv_xe_platform_gather_settings(table, table_count, place, engine->info, unit_mode, values, XE_SETTINGS_PER_ENGINE);
	if (count > XE_SETTINGS_PER_ENGINE)
		count = XE_SETTINGS_PER_ENGINE;

	/* Writes each register. */
	for (index = 0U; index < count; index++) {
		error = drv_xe_gt_write_setting(engine->gt, &values[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the engine holds the place's settings. */
	return 0;
}

/*
 * Programs one engine with its domain awake: the compute engines on (on
 * the render reset domain's engine), the status writes masked, the status
 * page, the mode, the ring not stopped, the defaults of the engines that
 * take them, the IP's settings of the engine (and of the render reset
 * domain on its first engine), and the idle delay.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine.c
 * (hw_engine_init(): the engine's save-restore list applied, then the
 * ring enabled, then adjust_idledly()).
 */
static int
xe_engine_program(
	struct xe_engine *engine,
	unsigned unit_mode)
{
	struct xe_gt *gt;
	uint32_t base;
	uint32_t uncached;
	uint32_t field;
	int error;

	gt = engine->gt;
	base = engine->info->mmio_base;

	/* Keeps the engine's registers awake while they are written. */
	error = drv_xe_gt_wake(gt, engine->domain);
	if (error != 0) {
		kern_logf("xe: %s GT: %s did not wake: %d\n", gt->name, engine->info->name, error);
		return error;
	}

	/* The compute engines are turned on with the render reset domain, when the GT has any. */
	if (unit_mode != 0U && (gt->engine_mask & (((uint64_t)XE_ENGINE_BIT(XE_ENGINE_COMPUTE_COUNT) - 1U) << XE_ENGINE_COMPUTE0)) != 0U)
		drv_xe_mmio_write32(&gt->mmio, XE_REG_RENDER_UNIT_MODE, (XE_RENDER_UNIT_COMPUTE << XE_MASKED_SHIFT) | XE_RENDER_UNIT_COMPUTE);

	/* No status write raises an interrupt; the status page is the engine's own. */
	drv_xe_mmio_write32(&gt->mmio, base + XE_ENGINE_STATUS_MASK, 0xffffffffU);
	drv_xe_mmio_write32(&gt->mmio, base + XE_ENGINE_STATUS_PAGE, (uint32_t)engine->status.ggtt_address);

	/* The mode the GuC schedules in, and the ring not stopped, read back so the write landed. */
	drv_xe_mmio_write32(&gt->mmio, base + XE_ENGINE_MODE, (XE_ENGINE_MODE_NO_LEGACY << XE_MASKED_SHIFT) | XE_ENGINE_MODE_NO_LEGACY);
	drv_xe_mmio_write32(&gt->mmio, base + XE_ENGINE_RING_MODE, XE_ENGINE_RING_STOP << XE_MASKED_SHIFT);
	(void)drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_RING_MODE);

	/* The engines read and write uncached where a command names no object control: the primary GT's, and the media GT's where the IP asks. */
	if (xe_engine_sets_default_control(gt) != 0) {
		uncached = gt->device->gts[XE_GT_PRIMARY].graphics->mocs_uncached;
		field = (XE_ENGINE_CONTROL_FIELD << XE_ENGINE_WRITE_CONTROL_SHIFT) |
			(XE_ENGINE_CONTROL_FIELD << XE_ENGINE_READ_CONTROL_SHIFT);
		drv_xe_mmio_write32(&gt->mmio,
				    base + XE_ENGINE_DEFAULT_CONTROL,
				    (field << XE_MASKED_SHIFT) |
				    (uncached << XE_ENGINE_WRITE_CONTROL_SHIFT) |
				    (uncached << XE_ENGINE_READ_CONTROL_SHIFT));
	}

	/* Memory reads at the command streamer's priority, where the IP has it. */
	if (gt->graphics != NULL && gt->graphics->priority_memory_read != 0U)
		drv_xe_mmio_write32(&gt->mmio,
				    base + XE_ENGINE_STREAMER_CHICKEN,
				    (XE_ENGINE_PRIORITY_READ << XE_MASKED_SHIFT) | XE_ENGINE_PRIORITY_READ);

	/* The IP's settings: the GT's on the engine's registers, the engine's own, and the reset domain's. */
	error = xe_engine_apply_settings(engine, XE_SETTING_GT, unit_mode);
	if (error == 0)
		error = xe_engine_apply_settings(engine, XE_SETTING_ENGINE, unit_mode);
	if (error == 0)
		error = xe_engine_apply_settings(engine, XE_SETTING_RESET_DOMAIN, unit_mode);
	if (error != 0) {
		drv_xe_gt_sleep(gt, engine->domain);

		kern_logf("xe: %s GT: the settings of %s were not written: %d\n", gt->name, engine->info->name, error);
		return error;
	}

	/* An idle delay the firmware left too long for the power context is shortened. */
	xe_engine_adjust_idle_delay(engine);

	drv_xe_gt_sleep(gt, engine->domain);

	/* Succeeded: the engine is set up. */
	return 0;
}

/*
 * Keeps an engine's idle delay within what its power context waits: a
 * delay as long as the wait or longer is cut to just under it, and the
 * bit that keeps the engine from switching contexts until a preemption is
 * cleared.  Only on an IP that needs the delay kept across a reset, and
 * once the GT's clock is known.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine.c
 * (adjust_idledly(), for the 16023105232 of drivers/gpu/drm/xe/xe_wa_oob.rules).
 * Unlike that procedure, a delay that is short enough is written back in
 * its own units when only the bit is cleared.
 */
static void
xe_engine_adjust_idle_delay(
	struct xe_engine *engine)
{
	struct xe_gt *gt;
	uint32_t base;
	uint32_t register_value;
	uint64_t unit_ps;
	uint64_t delay_ns;
	uint64_t longest_ns;
	uint32_t delay;
	unsigned changed;
	unsigned needed;

	gt = engine->gt;
	base = engine->info->mmio_base;

	/* Only an IP that keeps the delay across a reset needs it adjusted, and only with a known clock. */
	needed = 0U;
	if (gt->graphics != NULL)
		needed = gt->graphics->save_idle_delay;
	if (gt->media != NULL)
		needed = gt->media->save_idle_delay;
	if (needed == 0U || gt->tick_base_ps == 0U)
		return;

	/* The delay and the power context's longest wait, both in nanoseconds. */
	register_value = drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_IDLE_DELAY);
	delay = register_value & XE_ENGINE_IDLE_DELAY_MASK;
	unit_ps = 8U * (uint64_t)gt->tick_base_ps;
	delay_ns = ((uint64_t)delay * unit_ps + 500U) / 1000U;
	longest_ns = (uint64_t)(drv_xe_mmio_read32(&gt->mmio, base + XE_ENGINE_IDLE_LONGEST) & XE_ENGINE_IDLE_LONGEST_MASK) *
		XE_ENGINE_IDLE_LONGEST_NS;

	/* The inhibiting bit is always cleared. */
	changed = 0U;
	if ((register_value & XE_ENGINE_IDLE_INHIBIT) != 0U)
		changed = 1U;

	/* A delay as long as the wait is cut to just under it (to 0 when the wait is 0). */
	if (delay_ns >= longest_ns) {
		delay = 0U;
		if (longest_ns != 0U)
			delay = (uint32_t)(((longest_ns - 1U) * 1000U) / unit_ps);

		kern_logf("xe: %s GT: %s's idle delay of %u ns cut under its power context's %u ns\n",
		    gt->name,
		    engine->info->name,
		    (unsigned)delay_ns,
		    (unsigned)longest_ns);
		changed = 1U;
	}

	/* Writes the delay back without the inhibiting bit. */
	if (changed != 0U)
		drv_xe_mmio_write32(&gt->mmio, base + XE_ENGINE_IDLE_DELAY, delay & XE_ENGINE_IDLE_DELAY_MASK);
}

/*
 * Runs the GT's first job: a copy engine stores a word into a fresh
 * object through the GGTT, and the driver reads it back.  A GT without a
 * copy engine (the media GT) skips it.
 */
static int
xe_engine_first_job(
	struct xe_gt *gt)
{
	struct xe_engine *engine;
	struct xe_context *context;
	struct xe_object target;
	volatile uint32_t *word;
	uint32_t commands[4];
	unsigned index;
	int busy;
	int error;

	/* Finds the GT's first copy engine. */
	engine = NULL;
	for (index = 0U; index < gt->submission.engine_count; index++) {
		if (gt->submission.engines[index].info->hw_class == XE_HW_CLASS_COPY) {
			engine = &gt->submission.engines[index];
			break;
		}
	}

	/* A GT without a copy engine has no first job. */
	if (engine == NULL)
		return 0;

	/* The object the job writes into, zeroed. */
	error = drv_xe_object_create(gt->device, 4096U, &target);
	if (error != 0)
		return error;

	error = drv_xe_object_bind(gt->device, &target, gt->device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached);
	if (error != 0) {
		drv_xe_object_destroy(gt->device, &target);
		return error;
	}

	/* A context made from nothing, as no golden image exists yet. */
	error = drv_xe_context_create(engine, 0U, 0U, &context);
	if (error != 0) {
		drv_xe_object_destroy(gt->device, &target);
		return error;
	}

	/* Stores the word through the GGTT, and waits for the job's seqno. */
	commands[0] = XE_MI_STORE_DATA | XE_MI_STORE_DATA_GGTT | XE_MI_STORE_DATA_ONE_WORD;
	commands[1] = (uint32_t)target.ggtt_address;
	commands[2] = 0U;
	commands[3] = XE_ENGINE_FIRST_JOB_VALUE;
	error = xe_engine_run(engine, context, commands, 4U);
	busy = drv_xe_context_destroy(context);

	/* A context the GuC still holds may yet write the word: its object is never given back. */
	if (error != 0 && busy != 0) {
		kern_logf("xe: %s GT: first job on %s failed and may still run, its page is kept: %d\n",
		    gt->name,
		    engine->info->name,
		    error);
		return error;
	}

	/* The word must be in memory once the job is done. */
	word = target.buffer.address;
	if (error == 0 && *word != XE_ENGINE_FIRST_JOB_VALUE) {
		kern_logf("xe: %s GT: first job on %s finished but stored 0x%08x\n",
		    gt->name,
		    engine->info->name,
		    (unsigned)*word);
		error = EIO;
	}

	drv_xe_object_destroy(gt->device, &target);
	if (error != 0) {
		kern_logf("xe: %s GT: first job on %s failed: %d\n", gt->name, engine->info->name, error);
		return error;
	}

	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: %s GT: first job on %s ran through the GuC\n", gt->name, engine->info->name);

	/* Succeeded: the GuC schedules the driver's work. */
	return 0;
}

/*
 * Records one class's golden image on an engine of it: a context made
 * from nothing runs the class's setup commands, a second context runs a
 * job of nothing after it so the engine saves the first one's state, and
 * the first context's image is copied.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt.c
 * (xe_gt_record_default_lrcs(), emit_wa_job(), emit_nop_job()).
 */
static int
xe_engine_record_class(
	struct xe_gt *gt,
	struct xe_engine *engine)
{
	const struct xe_context_layout *layout;
	struct xe_context *primed;
	struct xe_context *switcher;
	uint32_t *image;
	uint32_t *words;
	unsigned count;
	unsigned hw_class;
	int error;

	layout = gt->device->gts[XE_GT_PRIMARY].graphics->contexts;
	hw_class = engine->info->hw_class;

	/* The class's setup commands, built in a buffer of their own. */
	words = kern_malloc(XE_SUBMIT_WORDS_MAX * sizeof(uint32_t));
	if (words == NULL)
		return ENOMEM;

	error = xe_engine_setup_commands(engine, words, XE_SUBMIT_WORDS_MAX, &count);
	if (error != 0) {
		kern_free(words);
		return error;
	}

	/* The context whose image becomes the golden one runs the setup. */
	error = drv_xe_context_create(engine, 0U, 0U, &primed);
	if (error != 0) {
		kern_free(words);
		return error;
	}

	error = xe_engine_run(engine, primed, words, count);
	kern_free(words);
	if (error != 0) {
		(void)drv_xe_context_destroy(primed);
		return error;
	}

	/* A second context runs, so the engine switches the first out and saves its state. */
	error = drv_xe_context_create(engine, 0U, 0U, &switcher);
	if (error != 0) {
		(void)drv_xe_context_destroy(primed);
		return error;
	}

	error = xe_engine_run(engine, switcher, NULL, 0U);
	(void)drv_xe_context_destroy(switcher);
	if (error != 0) {
		(void)drv_xe_context_destroy(primed);
		return error;
	}

	/* Keeps a copy of the saved image as the class's golden one. */
	image = kern_malloc(layout->image_bytes[hw_class]);
	if (image == NULL) {
		(void)drv_xe_context_destroy(primed);
		return ENOMEM;
	}

	kern_memcpy(image, primed->image, layout->image_bytes[hw_class]);
	(void)drv_xe_context_destroy(primed);
	gt->submission.golden[hw_class] = image;

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: %s GT: golden image of class %u recorded on %s (%u setup words)\n",
			gt->name,
			hw_class,
			engine->info->name,
			count);

	/* Succeeded: the class's later contexts start from the image. */
	return 0;
}

/* Runs one job of the kernel's on a context and waits for it. */
static int
xe_engine_run(
	struct xe_engine *engine,
	struct xe_context *context,
	const uint32_t *words,
	unsigned count)
{
	uint32_t seqno;
	unsigned slot;
	int error;

	/* A fresh context always has a free slot. */
	error = drv_xe_context_reserve(context, &slot);
	if (error != 0)
		return error;

	/* Writes the job and has the GuC schedule it. */
	error = drv_xe_context_submit(context, slot, words, count, 0U, NULL, &seqno);
	if (error != 0) {
		kern_logf("xe: %s GT: a job on %s was not submitted: %d\n", engine->gt->name, engine->info->name, error);
		return error;
	}

	/* Waits for the job's seqno. */
	error = drv_xe_context_wait(context, seqno, XE_ENGINE_JOB_TIMEOUT_MS);
	if (error != 0) {
		kern_logf("xe: %s GT: a job on %s did not finish: %d\n", engine->gt->name, engine->info->name, error);
		return error;
	}

	/* Succeeded: the job is done. */
	return 0;
}

/*
 * Writes the commands a class's golden image is primed with: the copy
 * engine's default object control (uncached) on the primary GT, the IP's
 * context settings of the class, and the render engine's 3D state.  Sets
 * count to the number of words.
 *
 * A context setting of a register that is not masked and keeps some bits
 * needs the register's value: the driver reads it once here, before any
 * context of the class has run, so it is the hardware's own, and the
 * register load writes the whole word.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine.c
 * (xe_hw_engine_setup_default_lrc_state(): BLIT_CCTL) and
 * drivers/gpu/drm/xe/xe_gt.c (emit_wa_job(): the context's save-restore
 * list as one register load, then the 3D state; that procedure reads and
 * changes a kept register on the engine instead).
 */
static int
xe_engine_setup_commands(
	struct xe_engine *engine,
	uint32_t *words,
	unsigned capacity,
	unsigned *count)
{
	const struct xe_context_layout *layout;
	const struct xe_register_setting *table;
	struct xe_register_value settings[XE_SETTINGS_PER_ENGINE];
	uint32_t offsets[XE_SETTINGS_PER_ENGINE + 1U];
	uint32_t values[XE_SETTINGS_PER_ENGINE + 1U];
	struct xe_gt *gt;
	uint32_t current;
	unsigned table_count;
	unsigned setting_count;
	unsigned register_count;
	unsigned index;
	int error;

	gt = engine->gt;
	layout = gt->device->gts[XE_GT_PRIMARY].graphics->contexts;

	/* A copy engine of the primary GT names its uncached object control for both directions. */
	register_count = 0U;
	if (engine->info->hw_class == XE_HW_CLASS_COPY && gt->graphics != NULL) {
		offsets[register_count] = engine->info->mmio_base + XE_ENGINE_COPY_CONTROL;
		values[register_count] = (gt->graphics->mocs_uncached << XE_ENGINE_COPY_WRITE_SHIFT) |
			(gt->graphics->mocs_uncached << XE_ENGINE_READ_CONTROL_SHIFT);
		register_count++;
	}

	/* The IP's context settings of the class; the tables fit the room (the host test checks). */
	table = xe_engine_settings(gt, &table_count);
	setting_count = drv_xe_platform_gather_settings(table, table_count, XE_SETTING_CONTEXT, engine->info, 0U, settings, XE_SETTINGS_PER_ENGINE);
	if (setting_count > XE_SETTINGS_PER_ENGINE)
		setting_count = XE_SETTINGS_PER_ENGINE;

	/* Each setting's whole word: the changed bits of a masked one, a kept register's other bits as they are. */
	for (index = 0U; index < setting_count; index++) {
		offsets[register_count] = settings[index].offset;
		if ((settings[index].flags & XE_SETTING_MASKED) != 0U) {
			values[register_count] = (settings[index].clear << XE_MASKED_SHIFT) | settings[index].set;
		} else {
			/* Reads the register's value with its domain awake. */
			error = drv_xe_gt_wake(gt, engine->domain);
			if (error != 0)
				return error;

			error = drv_xe_gt_steered_read32(gt, settings[index].offset, &current);
			drv_xe_gt_sleep(gt, engine->domain);
			if (error != 0)
				return error;

			values[register_count] = (current & ~settings[index].clear) | settings[index].set;
		}

		register_count++;
	}

	/* One register load of every register. */
	*count = 0U;
	if (register_count != 0U)
		*count = drv_xe_ring_load_registers(offsets, values, register_count, words, capacity);

	/* The render engine's 3D state, so later contexts do not inherit an earlier one's. */
	if (engine->info->hw_class == XE_HW_CLASS_RENDER)
		*count += drv_xe_ring_render_state(layout, words + *count, capacity - *count);

	/* Succeeded: the setup commands are written. */
	return 0;
}

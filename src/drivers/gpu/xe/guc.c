/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GuC of each GT: the microcontroller that schedules the GT's engines.
 *
 * Each GT loads the same GuC image.  The WOPCM, the GuC's own memory, is
 * split between the HuC and the GuC by whoever writes the split first and
 * stays locked until a cold boot or a function reset, so every start reads
 * the lock first and fits the GuC into what it finds.  The GuC is loaded
 * twice: a minimal load with an ADS that names no engines, enough for the
 * primary GT's GuC to hand out its hardware configuration table through the
 * message registers; then, after a reset of the GuC alone, the load the GT
 * runs with.  On the media GT the HuC is copied into the bottom of the
 * WOPCM just before that load and authenticated by the GuC once it runs
 * (huc.c).
 *
 * A load writes the parameters into scratch registers, sets the shim up,
 * gives the boot ROM the image's RSA key, has the DMA engine copy the
 * header and code from the GGTT into the WOPCM, and waits for the GuC's
 * status to say ready or report a failure.  The firmware's licence forbids
 * disassembly: a failure is diagnosed from the status register and the
 * GuC's log alone.
 *
 * The load the GT runs with gets the full ADS: the GT's engines and their
 * mapping, the workarounds of its IP, capture lists without registers,
 * each engine's register list and the places of the golden contexts.
 * Before it the engines are set up for the GuC.  After it the GuC's
 * interrupt is unmasked, the command transport is turned on and checked
 * with one request that is answered through it, the engines' interrupts
 * are unmasked, the GT runs its first job and records its golden contexts
 * (engine.c), which are copied into the ADS, and the submission is turned
 * on.
 *
 * A GT that sleeps (its submission's asleep flag is set from the sleep's
 * quiesce until the wake) must not be handed any work, for a context's
 * reserve waits for that flag with no deadline and nothing wakes it before
 * the GT's start returns.  So the start of a sleep's end, drv_xe_guc_restart(),
 * runs no job: the golden contexts are recorded already and are only copied
 * into the ADS again.
 */

#include "xe.h"
#include "regs.h"
#include <kern/clock.h>
#include <kern/kcrt.h>
#include <kern/klog.h>

#include <uapi/errno.h>

/*
 * How long a load may take before the driver gives up, in microseconds,
 * and how long one wait for a change of the status lasts.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (GUC_LOAD_RETRY_LIMIT of a release build, guc_wait_ucode(): 1 s per
 * wait).
 */
#define XE_GUC_LOAD_TIMEOUT_US		3000000U
#define XE_GUC_STATUS_STEP_US		1000U

/* How many times a request the GuC asked to retry, or lost, is sent again. */
#define XE_GUC_MESSAGE_RETRIES		3U

static int xe_guc_wopcm(struct xe_gt *gt);
static int xe_guc_objects(struct xe_gt *gt);
static uint32_t xe_guc_doorbells(struct xe_gt *gt);
static void xe_guc_build_ads(struct xe_gt *gt);
static void xe_guc_ads_config(struct xe_gt *gt, struct xe_ads_config *config, struct xe_ads_engine_registers *registers);
static int xe_guc_build_full_ads(struct xe_gt *gt);
static int xe_guc_check_transport(struct xe_gt *gt);
static void xe_guc_params(struct xe_gt *gt, int minimal);
static int xe_guc_load(struct xe_gt *gt, int minimal);
static int xe_guc_transfer(struct xe_gt *gt);
static int xe_guc_wait_ready(struct xe_gt *gt);
static int xe_guc_reset(struct xe_gt *gt);
static int xe_guc_read_hwconfig(struct xe_gt *gt);
static void xe_guc_masked_write(const struct xe_mmio *mmio, uint32_t offset, uint32_t bits, int set);

/*
 * Reads the family's GuC image, checks its header and version, and places
 * it in a GGTT-bound object both GTs load from.
 */
int
drv_xe_guc_image_init(
	struct xe_device *device)
{
	struct xe_guc_image *image;
	const struct xe_family_info *family;
	struct xe_firmware file;
	int error;

	image = &device->guc_image;
	family = device->family_info;

	/* Reads the file; without it the device stays with the firmware's picture. */
	error = drv_xe_firmware_request(&file, family->guc_file);
	if (error != 0)
		return error;

	/* Reads the header: the image must hold what it describes, in a release the interface knows. */
	error = drv_xe_guc_image_parse(file.data, file.size, &image->info);
	if (error != 0) {
		kern_logf("xe: GuC %s: the image's header is not usable: %d\n", family->guc_file, error);
		drv_xe_firmware_release(&file);
		return error;
	}

	/* The release must be the family's major version, no older than its minimum. */
	if (image->info.major != family->guc_min_major ||
	    image->info.minor < family->guc_min_minor ||
	    (image->info.minor == family->guc_min_minor &&
	     image->info.patch < family->guc_min_patch)) {
		kern_logf("xe: GuC %s: release %u.%u.%u, the driver needs %u.%u.%u or a later %u\n",
		    family->guc_file,
		    image->info.major,
		    image->info.minor,
		    image->info.patch,
		    family->guc_min_major,
		    family->guc_min_minor,
		    family->guc_min_patch,
		    family->guc_min_major);
		drv_xe_firmware_release(&file);
		return ENOTSUP;
	}

	/* Copies the whole file into an object the DMA engine and the boot ROM read through the GGTT. */
	error = drv_xe_object_create(device, file.size, &image->object);
	if (error != 0) {
		drv_xe_firmware_release(&file);
		return error;
	}

	kern_memcpy(image->object.buffer.address, file.data, file.size);
	drv_xe_firmware_release(&file);

	error = drv_xe_object_bind(device, &image->object, device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached);
	if (error != 0) {
		drv_xe_object_destroy(device, &image->object);
		return error;
	}

	image->ready = 1U;
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: GuC %s: release %u.%u.%u, interface %u.%u.%u, %u bytes of code, %u-byte key\n",
			family->guc_file,
			image->info.major,
			image->info.minor,
			image->info.patch,
			image->info.interface_major,
			image->info.interface_minor,
			image->info.interface_patch,
			(unsigned)image->info.code_bytes,
			(unsigned)image->info.rsa_bytes);

	/* Succeeded: both GTs can load the image. */
	return 0;
}

/*
 * Gives the GuC image's object back.
 */
void
drv_xe_guc_image_fini(
	struct xe_device *device)
{
	/* The image goes with its GGTT range. */
	drv_xe_object_destroy(device, &device->guc_image.object);
	device->guc_image.ready = 0U;
}

/*
 * Reports whether every engine class of a GT has its golden image recorded.
 */
static int
xe_guc_golden_recorded(
	const struct xe_gt *gt)
{
	unsigned index;

	/* Looks through the GT's engines for a class with no image. */
	for (index = 0U; index < gt->submission.engine_count; index++) {
		if (gt->submission.golden[gt->submission.engines[index].info->hw_class] == NULL)
			return 0;
	}

	/* Every class has its image. */
	return 1;
}

/*
 * Brings a GT's GuC up: the load, the command transport, the golden
 * contexts, the submission, the power management and the HuC.  `first` is 1
 * for the first start of a GT (and a start after a reset), which runs the
 * first job and records the golden contexts, and 0 for a restart, which
 * runs no job and copies the images recorded before into the ADS: no work
 * may be handed to a GT that sleeps (see the header).
 */
static int
xe_guc_bring_up(
	struct xe_gt *gt,
	unsigned first)
{
	int error;

	/* The image must have been read. */
	if (gt->device->guc_image.ready == 0U)
		return ENODEV;

	/* The GuC's objects: its ADS and its log. */
	error = xe_guc_objects(gt);
	if (error != 0)
		return error;

	/* Reads the WOPCM's lock and fits the GuC into it, or splits it. */
	error = xe_guc_wopcm(gt);
	if (error != 0)
		return error;

	/* The minimal load: an ADS without engines. */
	xe_guc_build_ads(gt);
	error = xe_guc_load(gt, 1);
	if (error != 0)
		return error;

	/* The primary GT's GuC hands out the hardware configuration table. */
	error = xe_guc_read_hwconfig(gt);
	if (error != 0)
		return error;

	/* Resets the GuC alone, dropping the minimal load. */
	error = xe_guc_reset(gt);
	if (error != 0)
		return error;

	/* Sets the engines up for the GuC, then loads the GuC the GT runs with, given the GT's engines. */
	error = drv_xe_engines_start(gt);
	if (error != 0)
		return error;

	error = xe_guc_build_full_ads(gt);
	if (error != 0)
		return error;

	/* The HuC goes into the WOPCM first, then the GuC that authenticates it. */
	drv_xe_huc_transfer(gt);
	error = xe_guc_load(gt, 0);
	if (error != 0)
		return error;

	/* Lets the GuC interrupt the host, then turns the command transport on. */
	drv_xe_irq_guc_enable(gt);

	/* The GuC may run the GT's contexts once it can be told of them. */
	drv_xe_submission_starting(gt);
	error = drv_xe_ct_enable(gt);
	if (error != 0)
		return error;

	/* Checks that a request through the transport is answered through it. */
	error = xe_guc_check_transport(gt);
	if (error != 0)
		return error;

	/* Lets the engines raise their user interrupts. */
	drv_xe_irq_engines_enable(gt);

	/* The first start runs the first job and records the golden contexts; a restart copies the recorded images into the ADS again and runs no job. */
	if (first != 0U) {
		error = drv_xe_engines_record_golden(gt);
		if (error != 0)
			return error;
	} else {
		drv_xe_guc_golden_install(gt);
	}

	/* Turns the submission on. */
	error = drv_xe_submission_enable(gt);
	if (error != 0)
		return error;

	/* The GuC manages the GT's frequency and sleep from here on (a failure there only leaves them as they are). */
	drv_xe_power_start(gt);

	/* The GuC authenticates the HuC (a failure there only leaves the video engines without it). */
	drv_xe_huc_authenticate(gt);

	/* Succeeded: the GuC runs, answers through its transport and schedules the GT's work. */
	return 0;
}

/*
 * Starts a GT's GuC for the first time, or after a reset: the first job
 * runs and the golden contexts are recorded.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc.c
 * (xe_uc_init(), xe_uc_init_post_hwconfig(), xe_uc_load_hw()) and
 * drivers/gpu/drm/xe/xe_guc.c (xe_guc_min_load_for_hwconfig(),
 * xe_guc_upload()).
 */
int
drv_xe_guc_start(
	struct xe_gt *gt)
{
	/* The first start runs the first job. */
	return xe_guc_bring_up(gt, 1U);
}

/*
 * Starts a GT's GuC again after a sleep: the same load, transport,
 * submission, power management and HuC, but no job.  The GT's submission
 * sleeps until the resume wakes it, and a context's reserve waits for
 * that with no deadline, so a job run here would never end; the golden
 * contexts recorded at the first start are copied into the ADS again, as
 * Linux's resume does (it records them at init only).
 *
 * Returns ENODEV, before anything is loaded, when a class has no golden
 * image: the caller hands the GT to the recovery, whose reset runs the
 * first start.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc.c
 * (xe_uc_load_hw()) and drivers/gpu/drm/xe/xe_gt.c (xe_gt_resume()).
 */
int
drv_xe_guc_restart(
	struct xe_gt *gt)
{
	/* A GT whose golden images were never recorded cannot be restarted without a job. */
	if (xe_guc_golden_recorded(gt) == 0)
		return ENODEV;

	/* Restarts without a job. */
	return xe_guc_bring_up(gt, 0U);
}

/*
 * Stops a running GuC by resetting it, so it reads no memory any more.
 */
void
drv_xe_guc_halt(
	struct xe_gt *gt)
{
	int error;

	/* A GuC that runs nothing needs no reset. */
	if (gt->guc.loaded == 0U)
		return;

	/* No sender may write to the transport of a GuC about to stop; the GGTT invalidations go back to the registers. */
	gt->submission.enabled = 0U;
	drv_xe_ct_halt(gt);

	/* Resets the GuC with its GT awake; a GT that does not wake keeps it running. */
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error != 0)
		return;

	(void)xe_guc_reset(gt);
	drv_xe_gt_sleep(gt, XE_WAKE_GT);
}

/*
 * Stops a GT's GuC and gives its objects back.
 */
void
drv_xe_guc_stop(
	struct xe_gt *gt)
{
	struct xe_device *device;

	device = gt->device;

	/* The render C-states come back from the GuC, then a running GuC is reset before the memory it reads goes away. */
	drv_xe_power_stop(gt);
	drv_xe_guc_halt(gt);

	/* A GuC still running keeps its objects, so it never reads memory given back. */
	if (gt->guc.loaded != 0U) {
		kern_logf("xe: %s GT: the GuC did not stop; its memory is kept\n", gt->name);
		return;
	}

	/* Stops the receiver and gives the transport, the engines' pages and the objects back. */
	drv_xe_ct_fini(gt);
	drv_xe_engines_fini(gt);
	drv_xe_power_fini(gt);
	drv_xe_object_destroy(device, &gt->guc.hwconfig);
	drv_xe_object_destroy(device, &gt->guc.log);
	drv_xe_object_destroy(device, &gt->guc.ads);
}

/*
 * Copies the golden contexts a GT recorded into its GuC's ADS, each where
 * the ADS names it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (xe_guc_ads_populate_post_load(), guc_golden_lrc_populate()).
 */
void
drv_xe_guc_golden_install(
	struct xe_gt *gt)
{
	struct xe_ads_engine_registers registers[XE_ENGINE_COUNT];
	const struct xe_context_layout *layout;
	struct xe_ads_config config;
	struct xe_engine *engine;
	uint8_t *blob;
	uint32_t offset;
	unsigned copied;
	unsigned index;
	int error;

	layout = gt->device->gts[XE_GT_PRIMARY].graphics->contexts;
	blob = gt->guc.ads.buffer.address;

	/* Where the ADS places each class's context. */
	xe_guc_ads_config(gt, &config, registers);

	/* Copies each recorded class's context, once per class (copied holds the classes done). */
	copied = 0U;
	for (index = 0U; index < gt->submission.engine_count; index++) {
		engine = &gt->submission.engines[index];
		if (gt->submission.golden[engine->info->hw_class] == NULL || (copied & (1U << engine->info->hw_class)) != 0U)
			continue;

		copied |= 1U << engine->info->hw_class;

		error = drv_xe_ads_golden_offset(&gt->guc.ads_layout, &config, engine->guc_class, &offset);
		if (error != 0)
			continue;

		kern_memcpy(blob + offset, gt->submission.golden[engine->info->hw_class], layout->image_bytes[engine->info->hw_class]);
	}
}

/*
 * Reads one value of the hardware configuration table the primary GT's
 * GuC wrote when it started.
 *
 * Returns 0 with the key's first value, ENOENT when the GuC gave no table
 * or the table does not hold the key, or EINVAL for a malformed table.
 */
int
drv_xe_guc_hwconfig_value(
	const struct xe_device *device,
	uint32_t key,
	uint32_t *value)
{
	const struct xe_guc *guc;
	int error;

	/* A GuC that has not given its table has nothing to read. */
	guc = &device->gts[XE_GT_PRIMARY].guc;
	if (guc->hwconfig.allocated == 0U || guc->hwconfig_bytes == 0U)
		return ENOENT;

	/* Looks the key up in the table's entries. */
	error = drv_xe_hwconfig_find(guc->hwconfig.buffer.address, guc->hwconfig_bytes, key, value);
	if (error != 0)
		return error;

	/* Succeeded: the value is the GuC's. */
	return 0;
}

/*
 * Sends a GT's GuC a request through its message registers and waits for
 * the reply.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (xe_guc_mmio_send_recv(), xe_guc_notify()).
 */
int
drv_xe_guc_message(
	struct xe_gt *gt,
	const uint32_t *request,
	unsigned words,
	uint32_t *data)
{
	uint32_t message;
	uint32_t doorbell;
	uint32_t reply;
	uint32_t answer_mask;
	unsigned attempt;
	unsigned index;
	unsigned type;
	int error;

	/* A request fills one to four message words. */
	if (words == 0U || words > XE_GUC_MESSAGE_WORDS)
		return EINVAL;

	/* Each GT's GuC has its own message words and doorbell. */
	message = XE_REG_GUC_MESSAGE_PRIMARY;
	doorbell = XE_REG_GUC_DOORBELL_PRIMARY;
	if (gt->index == XE_GT_MEDIA) {
		message = XE_REG_GUC_MESSAGE_MEDIA;
		doorbell = XE_REG_GUC_DOORBELL_MEDIA;
	}

	/* Sends the request until the GuC answers it for good. */
	for (attempt = 0U; attempt <= XE_GUC_MESSAGE_RETRIES; attempt++) {
		/* Writes the words, reads the last back to post them, and rings the GuC. */
		for (index = 0U; index < words; index++)
			drv_xe_mmio_write32(&gt->mmio, message + index * 4U, request[index]);
		(void)drv_xe_mmio_read32(&gt->mmio, message + (XE_GUC_MESSAGE_WORDS - 1U) * 4U);
		drv_xe_mmio_write32(&gt->mmio, doorbell, 0U);

		/* Waits for the first word to come from the GuC; a reply still zero was lost, as a reset clears it. */
		error = drv_xe_mmio_wait32(&gt->mmio,
					   message,
					   XE_HXG_FROM_GUC,
					   XE_HXG_FROM_GUC,
					   XE_GUC_REPLY_TIMEOUT_US,
					   1,
					   &reply);
		if (error != 0) {
			if (reply == 0U)
				continue;

			kern_logf("xe: %s GT: GuC request 0x%08x: no reply (0x%08x)\n",
			    gt->name,
			    (unsigned)request[0],
			    (unsigned)reply);
			return error;
		}

		/*
		 * A busy GuC answers later: success and failure differ in one bit,
		 * so the bits they share mark the final answer.
		 */
		type = (reply >> XE_HXG_TYPE_SHIFT) & XE_HXG_TYPE_MASK;
		if (type == XE_HXG_TYPE_BUSY) {
			answer_mask = (XE_HXG_TYPE_SUCCESS & XE_HXG_TYPE_FAILURE) << XE_HXG_TYPE_SHIFT;
			error = drv_xe_mmio_wait32(&gt->mmio,
						   message,
						   answer_mask,
						   answer_mask,
						   XE_GUC_BUSY_TIMEOUT_US,
						   1,
						   &reply);
			if (error != 0) {
				kern_logf("xe: %s GT: GuC request 0x%08x: still busy (0x%08x)\n",
				    gt->name,
				    (unsigned)request[0],
				    (unsigned)reply);
				return error;
			}

			type = (reply >> XE_HXG_TYPE_SHIFT) & XE_HXG_TYPE_MASK;
		}

		/* A GuC that asks for the request again gets it again. */
		if (type == XE_HXG_TYPE_RETRY)
			continue;

		/* A refused request reports the GuC's error and hint. */
		if (type == XE_HXG_TYPE_FAILURE) {
			kern_logf("xe: %s GT: GuC request 0x%08x refused: error 0x%x hint 0x%x\n",
			    gt->name,
			    (unsigned)request[0],
			    (unsigned)(reply & XE_HXG_ERROR_MASK),
			    (unsigned)((reply >> XE_HXG_HINT_SHIFT) & XE_HXG_HINT_MASK));
			return ENXIO;
		}

		/* Anything but success, or a reply not from the GuC, breaks the protocol. */
		if (type != XE_HXG_TYPE_SUCCESS || (reply & XE_HXG_FROM_GUC) == 0U) {
			kern_logf("xe: %s GT: GuC request 0x%08x: unexpected reply 0x%08x\n",
			    gt->name,
			    (unsigned)request[0],
			    (unsigned)reply);
			return EPROTO;
		}

		/* Succeeded: the reply's data. */
		*data = reply & XE_HXG_DATA_MASK;
		return 0;
	}

	/* The GuC kept asking for the request again, or kept losing it. */
	kern_logf("xe: %s GT: GuC request 0x%08x: no answer after %u tries\n",
	    gt->name,
	    (unsigned)request[0],
	    XE_GUC_MESSAGE_RETRIES + 1U);
	return ETIMEDOUT;
}

/*
 * Reads the WOPCM's lock and fits the GuC into the split found, or splits
 * the WOPCM and locks it.  This runs before every load sequence, because a
 * resume or a function reset may have unlocked it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wopcm.c
 * (xe_wopcm_init(), __wopcm_regs_locked(), __wopcm_init_regs()); Linux 7.2
 * drivers/gpu/drm/xe/xe_wopcm.c lines 233 to 247.
 */
static int
xe_guc_wopcm(
	struct xe_gt *gt)
{
	struct xe_guc *guc;
	uint32_t wopcm_bytes;
	uint32_t upload_bytes;
	uint32_t huc_bytes;
	uint32_t huc_agent;
	uint32_t size_register;
	uint32_t base_register;
	uint32_t last;
	int error;

	guc = &gt->guc;
	wopcm_bytes = gt->device->family_info->wopcm_bytes;
	upload_bytes = XE_CSS_HEADER_BYTES + gt->device->guc_image.info.code_bytes;
	huc_bytes = drv_xe_huc_upload_bytes(gt);
	gt->huc.room = 0U;

	/* A split locked by the firmware or an earlier system is the one to fit into. */
	size_register = drv_xe_mmio_read32(&gt->mmio, XE_REG_GUC_WOPCM_SIZE);
	base_register = drv_xe_mmio_read32(&gt->mmio, XE_REG_GUC_WOPCM_BASE);
	if ((size_register & XE_GUC_WOPCM_LOCKED) != 0U && (base_register & XE_GUC_WOPCM_VALID) != 0U) {
		guc->wopcm_base = base_register & XE_WOPCM_GUC_BASE_MASK;
		guc->wopcm_bytes = size_register & XE_WOPCM_GUC_SIZE_MASK;
		guc->wopcm_was_locked = 1U;

		/* The GuC must fit what was locked; the split is checked against the largest WOPCM, as Linux does. */
		error = drv_xe_wopcm_check(XE_WOPCM_LOCKED_MAX_BYTES, guc->wopcm_base, guc->wopcm_bytes, upload_bytes, 0U);
		if (error != 0) {
			kern_logf("xe: %s GT: the locked WOPCM split (GuC at 0x%x, %u KiB) cannot hold the GuC\n",
			    gt->name,
			    (unsigned)guc->wopcm_base,
			    (unsigned)(guc->wopcm_bytes / 1024U));
			return error;
		}

		/*
		 * The HuC fits only when the split leaves it room below the GuC
		 * and lets the GuC load it; otherwise the GT goes on without it
		 * (a cold boot or a function reset unlocks the WOPCM).
		 */
		if (huc_bytes != 0U) {
			error = drv_xe_wopcm_check(XE_WOPCM_LOCKED_MAX_BYTES, guc->wopcm_base, guc->wopcm_bytes, upload_bytes, huc_bytes);
			if (error == 0 && (base_register & XE_GUC_WOPCM_HUC_BY_GUC) != 0U)
				gt->huc.room = 1U;
			else
				kern_logf("xe: %s GT: HuC: the locked WOPCM split has no room for it; the video engines run without it\n", gt->name);
		}

		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: %s GT: WOPCM already locked: GuC at 0x%x, %u KiB\n",
				gt->name,
				(unsigned)guc->wopcm_base,
				(unsigned)(guc->wopcm_bytes / 1024U));
		return 0;
	}

	/* Splits the WOPCM: the HuC, when the GT loads one, at the bottom; the GuC above it and its margin. */
	guc->wopcm_was_locked = 0U;
	error = drv_xe_wopcm_partition(wopcm_bytes, upload_bytes, huc_bytes, &guc->wopcm_base, &guc->wopcm_bytes);
	if (error != 0 && huc_bytes != 0U) {
		kern_logf("xe: %s GT: HuC: the WOPCM cannot hold both; the video engines run without the HuC\n", gt->name);
		huc_bytes = 0U;
		error = drv_xe_wopcm_partition(wopcm_bytes, upload_bytes, 0U, &guc->wopcm_base, &guc->wopcm_bytes);
	}
	if (error != 0) {
		kern_logf("xe: %s GT: the GuC does not fit the WOPCM\n", gt->name);
		return error;
	}

	/* Writes the GuC's size; the hardware locks it. */
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_WOPCM_SIZE, guc->wopcm_bytes);
	last = drv_xe_mmio_read32(&gt->mmio, XE_REG_GUC_WOPCM_SIZE);
	if ((last & (XE_WOPCM_GUC_SIZE_MASK | XE_GUC_WOPCM_LOCKED)) != (guc->wopcm_bytes | XE_GUC_WOPCM_LOCKED)) {
		kern_logf("xe: %s GT: the WOPCM size did not lock (0x%08x)\n", gt->name, (unsigned)last);
		return EIO;
	}

	/* Writes the GuC's base, with the bit that lets the GuC load the HuC; the hardware marks it valid. */
	huc_agent = 0U;
	if (huc_bytes != 0U)
		huc_agent = XE_GUC_WOPCM_HUC_BY_GUC;
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_WOPCM_BASE, guc->wopcm_base | huc_agent);
	last = drv_xe_mmio_read32(&gt->mmio, XE_REG_GUC_WOPCM_BASE);
	if ((last & (XE_WOPCM_GUC_BASE_MASK | XE_GUC_WOPCM_VALID | huc_agent)) != (guc->wopcm_base | XE_GUC_WOPCM_VALID | huc_agent)) {
		kern_logf("xe: %s GT: the WOPCM base did not take (0x%08x)\n", gt->name, (unsigned)last);
		return EIO;
	}
	gt->huc.room = huc_bytes != 0U ? 1U : 0U;

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: %s GT: WOPCM split: GuC at 0x%x, %u KiB%s\n",
			gt->name,
			(unsigned)guc->wopcm_base,
			(unsigned)(guc->wopcm_bytes / 1024U),
			huc_bytes != 0U ? ", the HuC below it" : "");

	/* Succeeded: the split is locked. */
	return 0;
}

/*
 * Makes and binds the GuC's ADS, log and command transport, once: their
 * GGTT addresses go into the load parameters and the GuC's configuration,
 * so they stay for the GT's lifetime.
 *
 * The ADS describes the GT's engines less the security engine: its
 * firmware is not loaded, so the GuC is not given the engine.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine.c
 * (check_gsc_availability()).
 */
static int
xe_guc_objects(
	struct xe_gt *gt)
{
	struct xe_device *device;
	struct xe_guc *guc;
	uint32_t masks[XE_ADS_CLASSES];
	unsigned cached;
	unsigned engines;
	int error;

	device = gt->device;
	guc = &gt->guc;
	cached = device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached;

	/* Objects made by an earlier start are kept. */
	if (guc->ads.allocated != 0U)
		return 0;

	/* The submission's state, and the engines the GT submits to with their status pages. */
	drv_xe_submission_init(gt);
	error = drv_xe_engines_init(gt);
	if (error != 0)
		return error;

	/* The engines the ADS describes, and where its parts go for them and the image's private data. */
	guc->ads_engines = gt->engine_mask & ~XE_ENGINE_BIT(XE_ENGINE_SECURITY0);
	engines = drv_xe_ads_engine_masks(guc->ads_engines, masks);
	error = drv_xe_ads_layout(engines, device->guc_image.info.private_data_bytes, &guc->ads_layout);
	if (error != 0)
		return error;

	/* The ADS object, as large as its layout. */
	error = drv_xe_object_create(device, guc->ads_layout.bytes, &guc->ads);
	if (error != 0)
		return error;

	error = drv_xe_object_bind(device, &guc->ads, cached);
	if (error != 0)
		return error;

	/* The log: a page of headers and the crash, debug and capture logs. */
	error = drv_xe_object_create(device,
				     XE_GUC_LOG_HEADER_BYTES + XE_GUC_LOG_CRASH_BYTES + XE_GUC_LOG_DEBUG_BYTES + XE_GUC_LOG_CAPTURE_BYTES,
				     &guc->log);
	if (error != 0)
		return error;

	error = drv_xe_object_bind(device, &guc->log, cached);
	if (error != 0)
		return error;

	/* The command transport's rings and its receiver thread. */
	error = drv_xe_ct_init(gt);
	if (error != 0)
		return error;

	/* Succeeded: the GuC's objects are in the GGTT. */
	return 0;
}

/*
 * Reads how many doorbells each SQIDI of the GT has; the GT reports them
 * less one.  The GT domain must be awake.
 */
static uint32_t
xe_guc_doorbells(
	struct xe_gt *gt)
{
	uint32_t value;

	/* Reads the register that holds the count. */
	value = drv_xe_mmio_read32(&gt->mmio, XE_REG_DOORBELLS);

	/* The count's field, plus the one the GT leaves out. */
	return ((value >> XE_DOORBELLS_PER_SQIDI_SHIFT) & XE_DOORBELLS_PER_SQIDI_MASK) + 1U;
}

/* Writes the minimal ADS: no engines, the policies, and the doorbells of the GT. */
static void
xe_guc_build_ads(
	struct xe_gt *gt)
{
	struct xe_guc *guc;
	uint32_t doorbells;

	guc = &gt->guc;

	/* The doorbells each SQIDI has. */
	doorbells = xe_guc_doorbells(gt);

	/* Writes the blob at the ADS's GGTT address. */
	drv_xe_ads_build_minimal(guc->ads.buffer.address,
				 (size_t)guc->ads.bytes,
				 (uint32_t)guc->ads.ggtt_address,
				 guc->ads_layout.private_data,
				 doorbells);
}

/*
 * Works out what the full ADS describes of a GT: its engines, the
 * doorbells, the release the workarounds are weighed against, the
 * workarounds of its IP, the size of each class's golden context, and
 * each engine's register list (in registers, one entry per engine).
 */
static void
xe_guc_ads_config(
	struct xe_gt *gt,
	struct xe_ads_config *config,
	struct xe_ads_engine_registers *registers)
{
	const struct xe_guc_image_info *info;
	const struct xe_context_layout *layout;
	struct xe_engine *engine;
	struct xe_guc *guc;
	unsigned index;

	guc = &gt->guc;
	info = &gt->device->guc_image.info;
	layout = gt->device->gts[XE_GT_PRIMARY].graphics->contexts;
	kern_memset(config, 0, sizeof(*config));

	/* The engines by GuC class, the doorbells, and the release the workarounds are weighed against. */
	(void)drv_xe_ads_engine_masks(guc->ads_engines, config->engine_masks);
	config->doorbells = xe_guc_doorbells(gt);
	config->release = ((uint32_t)info->major << 16) | ((uint32_t)info->minor << 8) | info->patch;

	/* The workarounds of the GT's IP. */
	if (gt->graphics != NULL) {
		config->workarounds = gt->graphics->guc_workarounds;
		config->workaround_count = gt->graphics->guc_workaround_count;
	} else if (gt->media != NULL) {
		config->workarounds = gt->media->guc_workarounds;
		config->workaround_count = gt->media->guc_workaround_count;
	}

	/* Each engine's class gets a golden context of its image's size; each engine its register list. */
	config->engine_state_offset = layout->engine_state_offset;
	for (index = 0U; index < gt->submission.engine_count; index++) {
		engine = &gt->submission.engines[index];
		config->golden_bytes[engine->guc_class] = layout->image_bytes[engine->info->hw_class];
		registers[index].guc_class = engine->guc_class;
		registers[index].instance = engine->info->instance;
		registers[index].registers = engine->registers;
		registers[index].count = engine->register_count;
	}

	config->engine_registers = registers;
	config->engine_register_count = gt->submission.engine_count;
}

/*
 * Writes the full ADS the GT runs with: its engines, the doorbells, the
 * workarounds of its IP that the image's release knows, the register
 * lists and the places of the golden contexts.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (xe_guc_upload(): the full ADS before the load) and
 * drivers/gpu/drm/xe/xe_guc_ads.c (xe_guc_ads_populate()).
 */
static int
xe_guc_build_full_ads(
	struct xe_gt *gt)
{
	struct xe_ads_engine_registers registers[XE_ENGINE_COUNT];
	struct xe_ads_config config;
	struct xe_guc *guc;
	int error;

	guc = &gt->guc;

	/* What the ADS describes. */
	xe_guc_ads_config(gt, &config, registers);

	/* Writes the blob at the ADS's GGTT address. */
	error = drv_xe_ads_build_full(guc->ads.buffer.address,
				      (size_t)guc->ads.bytes,
				      (uint32_t)guc->ads.ggtt_address,
				      &guc->ads_layout,
				      &config);
	if (error != 0) {
		kern_logf("xe: %s GT: the full ADS could not be built: %d\n", gt->name, error);
		return error;
	}

	/* The golden contexts recorded by an earlier load go in at once. */
	drv_xe_guc_golden_install(gt);

	/* Succeeded: the ADS describes the GT. */
	return 0;
}

/*
 * Asks the GuC, through the command transport, for the size of its
 * hardware configuration table, a request with no effect, and reports the
 * answer and whether its interrupt came.  A refusal still shows the
 * transport works both ways; no reply at all means it does not.
 */
static int
xe_guc_check_transport(
	struct xe_gt *gt)
{
	struct xe_ct *ct;
	uint32_t request[3];
	uint32_t size;
	int error;

	ct = &gt->guc.ct;

	/* The table's size: an address and size of zero. */
	request[0] = 0U;
	request[1] = 0U;
	request[2] = 0U;
	error = drv_xe_ct_request(gt, XE_GUC_ACTION_READ_HWCONFIG, request, 3U, &size);

	/* A refusal came back through the transport, so the transport works. */
	if (error == ENXIO) {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: %s GT: command transport on: the GuC answered (with a refusal); %llu interrupts\n",
				gt->name,
				(unsigned long long)ct->interrupts);
		return 0;
	}

	/* No answer: the transport does not work. */
	if (error != 0) {
		kern_logf("xe: %s GT: the command transport does not answer: %d (%llu interrupts)\n",
		    gt->name,
		    error,
		    (unsigned long long)ct->interrupts);
		return error;
	}

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: %s GT: command transport on: hardware configuration of %u bytes; %llu interrupts\n",
			gt->name,
			(unsigned)size,
			(unsigned long long)ct->interrupts);

	/* Succeeded: the GuC answered through the transport. */
	return 0;
}

/*
 * Works out the load parameters.  The minimal load asks for no features and
 * no workarounds; the load the GT runs with asks for lite restore, and on a
 * GT with compute engines for the dual queue, so the GuC itself keeps the
 * render and compute engines from running different address spaces at
 * once.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (guc_init_params(), guc_init_params_post_hwconfig(),
 * guc_ctl_log_params_flags(), guc_ctl_debug_flags(),
 * guc_ctl_feature_flags(), guc_ctl_wa_flags(), needs_wa_dual_queue(),
 * guc_ctl_ads_flags(), guc_ctl_devid()).
 * Linux 7.2 drivers/gpu/drm/xe/xe_guc.c lines 188 to 227
 * (guc_ctl_wa_flags()).
 */
static void
xe_guc_params(
	struct xe_gt *gt,
	int minimal)
{
	struct xe_guc *guc;
	uint32_t log;
	unsigned index;

	guc = &gt->guc;

	/* Starts with every parameter zero. */
	for (index = 0U; index < XE_GUC_PARAM_COUNT; index++)
		guc->params[index] = 0U;

	/* The log buffer: its sizes less one in their units, and its address. */
	log = XE_GUC_LOG_VALID | XE_GUC_LOG_NOTIFY_HALF | XE_GUC_LOG_CAPTURE_IN_MIB;
	log |= (XE_GUC_LOG_CRASH_BYTES / (4U * 1024U) - 1U) << XE_GUC_LOG_CRASH_SHIFT;
	log |= (XE_GUC_LOG_DEBUG_BYTES / (4U * 1024U) - 1U) << XE_GUC_LOG_DEBUG_SHIFT;
	log |= (XE_GUC_LOG_CAPTURE_BYTES / (1024U * 1024U) - 1U) << XE_GUC_LOG_CAPTURE_SHIFT;
	log |= (uint32_t)(guc->log.ggtt_address >> 12) << XE_GUC_LOG_ADDRESS_SHIFT;
	guc->params[XE_GUC_PARAM_LOG] = log;

	/* No verbose logging; the ADS by its page; the device and revision. */
	guc->params[XE_GUC_PARAM_DEBUG] = XE_GUC_DEBUG_VERBOSE_OFF;
	guc->params[XE_GUC_PARAM_ADS] = (uint32_t)(guc->ads.ggtt_address >> 12) << XE_GUC_ADS_ADDRESS_SHIFT;
	guc->params[XE_GUC_PARAM_DEVICE] = ((uint32_t)gt->device->product << 16) | gt->device->revision;

	/* The minimal load asks for nothing more. */
	if (minimal)
		return;

	/* The features, and the dual queue where compute engines share the GT with render. */
	guc->params[XE_GUC_PARAM_FEATURES] = XE_GUC_FEATURE_LITE_RESTORE | XE_GUC_FEATURE_SLPC;
	if ((gt->engine_mask & (((uint64_t)((1U << XE_ENGINE_COMPUTE_COUNT) - 1U)) << XE_ENGINE_COMPUTE0)) != 0U)
		guc->params[XE_GUC_PARAM_WORKAROUNDS] |= XE_GUC_WA_DUAL_QUEUE;

	/* The workarounds the GT's IP asks the GuC for besides the dual queue. */
	if (gt->graphics != NULL)
		guc->params[XE_GUC_PARAM_WORKAROUNDS] |= gt->graphics->guc_control_workarounds;
	if (gt->media != NULL)
		guc->params[XE_GUC_PARAM_WORKAROUNDS] |= gt->media->guc_control_workarounds;
}

/*
 * Loads the GuC: parameters, shim, RSA key, DMA, and the wait for ready.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (__xe_guc_upload(), guc_write_params(), guc_prepare_xfer(),
 * guc_xfer_rsa()).
 * Linux 7.2 drivers/gpu/drm/xe/xe_guc.c lines 1004 to 1019
 * (guc_prepare_xfer(): the index only from graphics 20 on).
 */
static int
xe_guc_load(
	struct xe_gt *gt,
	int minimal)
{
	const struct xe_guc_image *image;
	const uint8_t *key;
	uint32_t key_word;
	uint32_t shim;
	uint32_t mask;
	unsigned index;
	unsigned byte;
	int error;

	image = &gt->device->guc_image;

	/* Writes the parameters: scratch 0 is cleared, 1 to 14 take them. */
	xe_guc_params(gt, minimal);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_SCRATCH, 0U);
	for (index = 0U; index < XE_GUC_PARAM_COUNT; index++)
		drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_SCRATCH + (1U + index) * 4U, gt->guc.params[index]);

	/* Sets the shim up before the DMA: read caches, clock gating, and, where the IP takes one, the uncached control state. */
	shim = XE_GUC_SHIM_CACHE_LOGIC | XE_GUC_SHIM_CACHE_SRAM | XE_GUC_SHIM_CACHE_WOPCM | XE_GUC_SHIM_CLOCK_GATING;
	if (gt->device->gts[XE_GT_PRIMARY].graphics->no_guc_shim_mocs == 0U)
		shim |= gt->device->gts[XE_GT_PRIMARY].graphics->mocs_uncached << XE_GUC_SHIM_MOCS_SHIFT;
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_SHIM, shim);

	/* Enables the doorbells and lets the GuC's timer interrupt through. */
	drv_xe_mmio_write32(&gt->mmio, XE_REG_POWER_CONFIG, XE_POWER_DOORBELLS_ENABLED);
	mask = drv_xe_mmio_read32(&gt->mmio, XE_REG_POWER_INTERRUPT_MASK);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_POWER_INTERRUPT_MASK, mask & ~XE_POWER_TIMER_MASKED);

	/*
	 * Gives the boot ROM the RSA key that follows the code: a large key by
	 * its GGTT address, a small one word by word in the scratch registers.
	 */
	if (image->info.rsa_bytes > XE_GUC_RSA_REGISTER_BYTES) {
		drv_xe_mmio_write32(&gt->mmio,
				    XE_REG_GUC_RSA_SCRATCH,
				    (uint32_t)image->object.ggtt_address + XE_CSS_HEADER_BYTES + image->info.code_bytes);
	} else {
		key = (const uint8_t *)image->object.buffer.address + XE_CSS_HEADER_BYTES + image->info.code_bytes;
		for (index = 0U; index < XE_GUC_RSA_REGISTERS; index++) {
			/* Words past the key's end are zero. */
			key_word = 0U;
			for (byte = 0U; byte < 4U; byte++) {
				if (index * 4U + byte < image->info.rsa_bytes)
					key_word |= (uint32_t)key[index * 4U + byte] << (byte * 8U);
			}

			drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_RSA_SCRATCH + index * 4U, key_word);
		}
	}

	/* Copies the header and code into the WOPCM. */
	error = xe_guc_transfer(gt);
	if (error != 0)
		return error;

	/* From here the GuC runs the image, whether or not it comes up. */
	gt->guc.loaded = 1U;

	/* Waits for the GuC to say ready, or to report why it is not. */
	error = xe_guc_wait_ready(gt);
	if (error != 0)
		return error;

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: %s GT: GuC %s load ready (status 0x%08x)\n",
			gt->name,
			minimal ? "minimal" : "full",
			(unsigned)gt->guc.status);

	/* Succeeded: the GuC runs. */
	return 0;
}

/*
 * Has the DMA engine copy the GuC image's header and code from the GGTT to
 * the code's place in the WOPCM.
 */
static int
xe_guc_transfer(
	struct xe_gt *gt)
{
	const struct xe_guc_image *image;
	int error;

	/* The image's start in the GGTT; the header and the code in one copy, the key not copied. */
	image = &gt->device->guc_image;
	error = drv_xe_guc_dma(gt,
			       image->object.ggtt_address,
			       XE_GUC_CODE_WOPCM_OFFSET,
			       XE_CSS_HEADER_BYTES + image->info.code_bytes,
			       XE_GUC_DMA_MOVE);
	if (error != 0) {
		kern_logf("xe: %s GT: the GuC image's DMA did not finish\n", gt->name);
		return error;
	}

	/* Succeeded: the WOPCM holds the image. */
	return 0;
}

/*
 * Has the DMA engine copy bytes from a GGTT address into the WOPCM.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw.c
 * (uc_fw_xfer()).
 */
int
drv_xe_guc_dma(
	struct xe_gt *gt,
	uint64_t source,
	uint32_t target,
	uint32_t bytes,
	uint32_t flags)
{
	uint32_t last;
	int error;

	/* The source in the GGTT. */
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_DMA_SOURCE_LOW, (uint32_t)source);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_DMA_SOURCE_HIGH, (uint32_t)(source >> 32) | XE_GUC_DMA_SPACE_GGTT);

	/* The target in the WOPCM. */
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_DMA_TARGET_LOW, target);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_DMA_TARGET_HIGH, XE_GUC_DMA_SPACE_WOPCM);

	/* The size, then the start with the caller's bits; the start bit clears when the copy is done. */
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GUC_DMA_SIZE, bytes);
	xe_guc_masked_write(&gt->mmio, XE_REG_GUC_DMA_CONTROL, flags | XE_GUC_DMA_START, 1);
	error = drv_xe_mmio_wait32(&gt->mmio,
				   XE_REG_GUC_DMA_CONTROL,
				   XE_GUC_DMA_START,
				   0U,
				   XE_GUC_DMA_TIMEOUT_US,
				   1,
				   &last);

	/* Clears the caller's bits whether or not the copy finished. */
	xe_guc_masked_write(&gt->mmio, XE_REG_GUC_DMA_CONTROL, flags, 0);
	if (error != 0) {
		kern_logf("xe: %s GT: a DMA into the WOPCM did not finish (control 0x%08x)\n", gt->name, (unsigned)last);
		return error;
	}

	/* Succeeded: the WOPCM holds the bytes. */
	return 0;
}

/*
 * Waits for the GuC's status to say ready or report a failure, up to the
 * load's bound, and logs what it last showed.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (guc_wait_ucode(), guc_load_done()).
 */
static int
xe_guc_wait_ready(
	struct xe_gt *gt)
{
	uint32_t status;
	uint64_t waited;
	int done;

	/* Reads the status in short steps until it settles or the bound is spent. */
	waited = 0U;
	for (;;) {
		/* A ready or failed status ends the wait. */
		status = drv_xe_mmio_read32(&gt->mmio, XE_REG_GUC_STATUS);
		done = drv_xe_guc_status_done(status);
		if (done != 0)
			break;

		/* The bound is spent. */
		if (waited >= XE_GUC_LOAD_TIMEOUT_US)
			break;

		kern_usleep_range(XE_GUC_STATUS_STEP_US, XE_GUC_STATUS_STEP_US * 2U);
		waited += XE_GUC_STATUS_STEP_US;
	}

	gt->guc.status = status;

	/* A GuC that is not ready says where it stopped: kernel state, boot ROM state. */
	if (done != 1) {
		kern_logf("xe: %s GT: GuC load %s: status 0x%08x (kernel 0x%02x, boot ROM 0x%02x)\n",
		    gt->name,
		    done < 0 ? "failed" : "timed out",
		    (unsigned)status,
		    (unsigned)((status >> XE_GUC_STATUS_KERNEL_SHIFT) & XE_GUC_STATUS_KERNEL_MASK),
		    (unsigned)((status >> XE_GUC_STATUS_BOOT_SHIFT) & XE_GUC_STATUS_BOOT_MASK));
		if (done < 0)
			return EIO;
		return ETIMEDOUT;
	}

	/* Succeeded: the GuC is ready. */
	return 0;
}

/*
 * Resets the GuC alone and checks that its core is held in reset.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (xe_guc_reset()).
 */
static int
xe_guc_reset(
	struct xe_gt *gt)
{
	uint32_t last;
	uint32_t status;
	int error;

	/* Asks for the GuC's reset and waits for the hardware to finish it. */
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GT_RESET, XE_GT_RESET_GUC);
	error = drv_xe_mmio_wait32(&gt->mmio,
				   XE_REG_GT_RESET,
				   XE_GT_RESET_GUC,
				   0U,
				   XE_GT_RESET_GUC_TIMEOUT_US,
				   0,
				   &last);
	if (error != 0) {
		kern_logf("xe: %s GT: the GuC reset did not finish (0x%08x)\n", gt->name, (unsigned)last);
		return error;
	}

	/* The core must now be held in reset. */
	status = drv_xe_mmio_read32(&gt->mmio, XE_REG_GUC_STATUS);
	if ((status & XE_GUC_STATUS_IN_RESET) == 0U) {
		kern_logf("xe: %s GT: after its reset the GuC's core is not held (status 0x%08x)\n",
		    gt->name,
		    (unsigned)status);
		return EIO;
	}

	gt->guc.loaded = 0U;

	/* Succeeded: the GuC runs nothing. */
	return 0;
}

/*
 * Asks the primary GT's GuC for the size of its hardware configuration
 * table and has it written into an object.  The media GT's GuC has the same
 * table, so it is not asked.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_hwconfig.c
 * (xe_guc_hwconfig_init(), guc_hwconfig_size(), guc_hwconfig_copy()).
 */
static int
xe_guc_read_hwconfig(
	struct xe_gt *gt)
{
	struct xe_device *device;
	struct xe_guc *guc;
	uint32_t request[4];
	uint32_t size;
	uint32_t data;
	int error;

	device = gt->device;
	guc = &gt->guc;

	/* Only the primary GT asks, and only once. */
	if (gt->index != XE_GT_PRIMARY)
		return 0;
	if (guc->hwconfig.allocated != 0U)
		return 0;

	/* Asks for the table's size: an address and size of zero. */
	request[0] = (XE_HXG_TYPE_REQUEST << XE_HXG_TYPE_SHIFT) | XE_GUC_ACTION_READ_HWCONFIG;
	request[1] = 0U;
	request[2] = 0U;
	request[3] = 0U;
	error = drv_xe_guc_message(gt, request, 4U, &size);
	if (error != 0)
		return error;

	/* An empty table is a GuC that does not describe the hardware. */
	if (size == 0U)
		return EINVAL;

	/* Makes the object the GuC writes the table into. */
	error = drv_xe_object_create(device, size, &guc->hwconfig);
	if (error != 0)
		return error;

	error = drv_xe_object_bind(device, &guc->hwconfig, device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached);
	if (error != 0)
		return error;

	/* Asks for the table at the object's GGTT address. */
	request[1] = (uint32_t)guc->hwconfig.ggtt_address;
	request[2] = (uint32_t)(guc->hwconfig.ggtt_address >> 32);
	request[3] = size;
	error = drv_xe_guc_message(gt, request, 4U, &data);
	if (error != 0)
		return error;

	guc->hwconfig_bytes = size;
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: %s GT: the GuC's hardware configuration table is %u bytes\n", gt->name, (unsigned)size);

	/* Succeeded: the table is in the object. */
	return 0;
}

/* Sets or clears bits of a masked register: the high half says which low bits the write changes. */
static void
xe_guc_masked_write(
	const struct xe_mmio *mmio,
	uint32_t offset,
	uint32_t bits,
	int set)
{
	uint32_t value;

	/* The mask bits name the bits; the low half gives their new value. */
	value = bits << 16;
	if (set)
		value |= bits;

	drv_xe_mmio_write32(mmio, offset, value);
}

/*
 * ==== The sleep ====
 */

/*
 * Makes a GT's GuC drop what it keeps of the driver before a sleep.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (xe_guc_suspend(), xe_guc_sanitize()).
 */
int
drv_xe_guc_park_for_sleep(
	struct xe_gt *gt)
{
	uint32_t request[1];
	uint32_t data;
	int error;

	/* A GuC that is not loaded keeps nothing of the driver. */
	if (gt->guc.loaded == 0U)
		return 0;

	/* Asks the GuC to drop the driver's state, through the message registers, as the transport may be about to stop. */
	request[0] = (XE_HXG_TYPE_REQUEST << XE_HXG_TYPE_SHIFT) | XE_H2G_DROP_CLIENT_STATE;
	data = 0U;
	error = drv_xe_guc_message(gt, request, 1U, &data);
	if (error != 0) {
		kern_logf("xe: %s GT: the GuC did not drop its state for the sleep: %d\n", gt->name, error);
		return error;
	}

	/* The GuC is let go as a halt does: the transport and the submission off, the GuC reset and not loaded. */
	drv_xe_guc_halt(gt);
	if (gt->guc.loaded != 0U) {
		kern_logf("xe: %s GT: the GuC did not stop for the sleep\n", gt->name);
		return EIO;
	}

	/* Succeeded: the GuC holds nothing of the driver. */
	return 0;
}

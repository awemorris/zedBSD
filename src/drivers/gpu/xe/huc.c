/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The HuC of the media GT: the microcontroller of the video engines.
 *
 * A device with a media GT reads the family's HuC image once, checks its
 * headers and keeps the whole file in a GGTT-bound object.  On every
 * start of the media GT's GuC the WOPCM split gives the HuC room at its
 * bottom; the DMA engine copies the HuC's header and code there just
 * before the GuC's own load, and once the GuC answers through its command
 * transport the GuC is asked to authenticate the HuC with the image's RSA
 * key, which is what unprotected media work needs.  A HuC that survived a
 * GT reset is still authenticated and is not asked again.
 *
 * The HuC is optional: the Vulkan video paths do not use it, so a missing
 * file, a WOPCM locked without room for it, a failed copy or a refused
 * authentication are logged and the GT starts without it.  The firmware's
 * licence forbids disassembly; a failure is diagnosed from the status
 * register and the GuC's answer alone.  The GSC, which authenticates the
 * HuC for protected content, is not loaded.
 */

#include "xe.h"
#include "regs.h"
#include <kern/klog.h>
#include <kern/kcrt.h>

#include <uapi/errno.h>

/*
 * Reads the family's HuC image into a GGTT-bound object, on a device with
 * a media GT.
 */
void
drv_xe_huc_image_init(
	struct xe_device *device)
{
	struct xe_huc_image *image;
	const struct xe_family_info *family;
	struct xe_firmware file;
	int error;

	image = &device->huc_image;
	family = device->family_info;
	image->ready = 0U;

	/* Only the media GT has a HuC. */
	if (device->gts[XE_GT_MEDIA].present == 0U || family->huc_file == NULL)
		return;

	/* Reads the file; without it the media GT starts without its HuC. */
	error = drv_xe_firmware_request(&file, family->huc_file);
	if (error != 0) {
		kern_logf("xe: HuC %s: not read (%d); the video engines run without it\n", family->huc_file, error);
		return;
	}

	/* Reads the headers: the image must hold the code and key they describe. */
	error = drv_xe_huc_image_parse(file.data, file.size, &image->info);
	if (error != 0) {
		kern_logf("xe: HuC %s: the image's headers are not usable: %d\n", family->huc_file, error);
		drv_xe_firmware_release(&file);
		return;
	}

	/* Copies the whole file into an object the DMA engine and the GuC read through the GGTT. */
	error = drv_xe_object_create(device, file.size, &image->object);
	if (error != 0) {
		kern_logf("xe: HuC %s: no memory for the image: %d\n", family->huc_file, error);
		drv_xe_firmware_release(&file);
		return;
	}

	kern_memcpy(image->object.buffer.address, file.data, file.size);
	drv_xe_firmware_release(&file);

	error = drv_xe_object_bind(device, &image->object, device->gts[XE_GT_PRIMARY].graphics->pat_kernel_cached);
	if (error != 0) {
		kern_logf("xe: HuC %s: the image could not be bound: %d\n", family->huc_file, error);
		drv_xe_object_destroy(device, &image->object);
		return;
	}

	image->ready = 1U;
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: HuC %s: release %u.%u.%u, %u bytes of code, %u-byte key%s\n",
			family->huc_file,
			image->info.major,
			image->info.minor,
			image->info.patch,
			(unsigned)image->info.code_bytes,
			(unsigned)image->info.rsa_bytes,
			image->info.cpd != 0U ? " (CPD)" : "");
}

/*
 * Gives the HuC image's object back.
 */
void
drv_xe_huc_image_fini(
	struct xe_device *device)
{
	/* An image that was never read has no object. */
	if (device->huc_image.ready == 0U)
		return;

	drv_xe_object_destroy(device, &device->huc_image.object);
	device->huc_image.ready = 0U;
}

/*
 * Reports the bytes a GT's WOPCM split must leave for the HuC: its header
 * and code on the media GT of a device whose image was read, else none.
 */
uint32_t
drv_xe_huc_upload_bytes(
	const struct xe_gt *gt)
{
	const struct xe_huc_image *image;

	/* The primary GT has no HuC, nor a device whose image was not read. */
	image = &gt->device->huc_image;
	if (gt->index != XE_GT_MEDIA || image->ready == 0U)
		return 0U;

	/* Succeeded: the header and the code the DMA copies. */
	return XE_CSS_HEADER_BYTES + image->info.code_bytes;
}

/*
 * Copies the HuC's header and code into the bottom of the WOPCM, before
 * the GuC's load, when the split left it room.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc.c
 * (xe_uc_load_hw(): the HuC before the GuC) and
 * drivers/gpu/drm/xe/xe_huc.c (xe_huc_upload()).
 */
void
drv_xe_huc_transfer(
	struct xe_gt *gt)
{
	const struct xe_huc_image *image;
	int error;

	gt->huc.transferred = 0U;
	gt->huc.authenticated = 0U;

	/* A GT without room for the HuC loads none. */
	if (gt->huc.room == 0U)
		return;

	/* The source: the CSS header inside the file; the copy takes the header and the code, not the key. */
	image = &gt->device->huc_image;
	error = drv_xe_guc_dma(gt,
			       image->object.ggtt_address + image->info.css_offset,
			       XE_HUC_WOPCM_OFFSET,
			       XE_CSS_HEADER_BYTES + image->info.code_bytes,
			       XE_GUC_DMA_HUC);
	if (error != 0) {
		kern_logf("xe: %s GT: HuC: the image's DMA failed (%d); the video engines run without it\n", gt->name, error);
		return;
	}

	/* Succeeded: the GuC finds the HuC in the WOPCM. */
	gt->huc.transferred = 1U;
}

/*
 * Has the GuC authenticate the HuC it was given, once its command
 * transport answers.  A HuC still authenticated from before a GT reset is
 * not asked again.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_huc.c
 * (xe_huc_auth(), xe_huc_is_authenticated()) and
 * drivers/gpu/drm/xe/xe_guc.c (xe_guc_auth_huc()).
 */
void
drv_xe_huc_authenticate(
	struct xe_gt *gt)
{
	const struct xe_huc_image *image;
	uint32_t payload[1];
	uint32_t reply;
	uint64_t key;
	uint32_t status;
	int error;

	/* Only a HuC that was copied in. */
	if (gt->huc.transferred == 0U)
		return;

	/* A HuC that survived a reset is still authenticated. */
	status = drv_xe_mmio_read32(&gt->mmio, XE_REG_HUC_STATUS);
	if ((status & XE_HUC_AUTHENTICATED) != 0U) {
		gt->huc.authenticated = 1U;
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: %s GT: HuC already authenticated\n", gt->name);
		return;
	}

	/* The request names the GGTT address of the image's RSA key, right after its code. */
	image = &gt->device->huc_image;
	key = image->object.ggtt_address + image->info.css_offset + XE_CSS_HEADER_BYTES + image->info.code_bytes;
	if ((key >> 32) != 0U) {
		kern_logf("xe: %s GT: HuC: the key's GGTT address 0x%llx is out of the GuC's reach\n",
		    gt->name,
		    (unsigned long long)key);
		return;
	}
	payload[0] = (uint32_t)key;
	error = drv_xe_ct_request(gt, XE_GUC_ACTION_AUTHENTICATE_HUC, payload, 1U, &reply);
	if (error != 0) {
		kern_logf("xe: %s GT: HuC: the GuC refused to authenticate it (%d); the video engines run without it\n", gt->name, error);
		return;
	}

	/* The status says so within the bound. */
	error = drv_xe_mmio_wait32(&gt->mmio,
				   XE_REG_HUC_STATUS,
				   XE_HUC_AUTHENTICATED,
				   XE_HUC_AUTHENTICATED,
				   XE_HUC_AUTH_TIMEOUT_US,
				   1,
				   &status);
	if (error != 0) {
		kern_logf("xe: %s GT: HuC: not authenticated (status 0x%08x); the video engines run without it\n",
		    gt->name,
		    (unsigned)status);
		return;
	}

	/* Succeeded: unprotected media work may use the HuC. */
	gt->huc.authenticated = 1U;
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: %s GT: HuC authenticated by the GuC\n", gt->name);
}

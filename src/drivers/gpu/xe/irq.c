/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe device's interrupt summary.
 *
 * The device has one tile.  Its master register sits above the graphics
 * master, which sits above the banks of the engines of both GTs, the GuC
 * of each GT, the power unit and the miscellaneous unit.  These registers
 * are absolute: both GTs reach the same ones, so every change takes the
 * device's interrupt lock.  The display's interrupts belong to the display
 * and are not touched here; the firmware's picture keeps running.
 */

#include "xe.h"
#include "regs.h"

static void xe_irq_block_reset(const struct xe_mmio *mmio, uint32_t block);

/*
 * Turns off and masks every interrupt source of the device and clears the
 * masters.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_irq.c
 * (xe_irq_reset(), dg1_intr_disable(), gt_irq_reset(), mask_and_disable(),
 * dg1_irq_reset_mstr()).
 */
void
drv_xe_irq_reset(
	struct xe_device *device)
{
	const struct xe_mmio *mmio;
	const struct xe_gt *primary;
	const struct xe_gt *media;
	uint32_t pending;
	unsigned long enabled;

	/* The absolute registers are reached through the primary GT's view. */
	primary = &device->gts[XE_GT_PRIMARY];
	media = &device->gts[XE_GT_MEDIA];
	mmio = &primary->mmio;

	/* Changes the shared summary registers one writer at a time. */
	enabled = spin_lock_irqsave(&device->interrupt_lock);

	/* Stops the tile's master, then acknowledges what it had latched. */
	drv_xe_mmio_write32(mmio, XE_REG_TILE_INTERRUPT, 0U);
	pending = drv_xe_mmio_read32(mmio, XE_REG_TILE_INTERRUPT);
	if (pending != 0U)
		drv_xe_mmio_write32(mmio, XE_REG_TILE_INTERRUPT, pending);

	/* Turns off the engine classes of both GTs. */
	drv_xe_mmio_write32(mmio, XE_REG_RENDER_COPY_ENABLE, 0U);
	drv_xe_mmio_write32(mmio, XE_REG_VIDEO_ENHANCE_ENABLE, 0U);
	drv_xe_mmio_write32(mmio, XE_REG_COMPUTE_ENABLE, 0U);

	/* Masks every engine's bank. */
	drv_xe_mmio_write32(mmio, XE_REG_RENDER_MASK, 0xffffffffU);
	drv_xe_mmio_write32(mmio, XE_REG_COPY_MASK, 0xffffffffU);
	drv_xe_mmio_write32(mmio, XE_REG_VIDEO_0_1_MASK, 0xffffffffU);
	drv_xe_mmio_write32(mmio, XE_REG_VIDEO_2_3_MASK, 0xffffffffU);
	drv_xe_mmio_write32(mmio, XE_REG_ENHANCE_0_1_MASK, 0xffffffffU);
	drv_xe_mmio_write32(mmio, XE_REG_COMPUTE_0_1_MASK, 0xffffffffU);
	drv_xe_mmio_write32(mmio, XE_REG_COMPUTE_2_3_MASK, 0xffffffffU);

	/* The second copy engine's bank is there only when the IP has that engine. */
	if (primary->graphics != NULL &&
	    (primary->graphics->engine_mask & XE_ENGINE_BIT(XE_ENGINE_COPY8)) != 0U)
		drv_xe_mmio_write32(mmio, XE_REG_COPY_7_8_MASK, 0xffffffffU);

	/* The security engine's and crypto banks are there when the media IP has the engine. */
	if (media->media != NULL &&
	    (media->media->engine_mask & XE_ENGINE_BIT(XE_ENGINE_SECURITY0)) != 0U) {
		drv_xe_mmio_write32(mmio, XE_REG_SECURITY_ENABLE, 0U);
		drv_xe_mmio_write32(mmio, XE_REG_SECURITY_MASK, 0xffffffffU);
		drv_xe_mmio_write32(mmio, XE_REG_SECURITY_HECI_MASK, 0xffffffffU);
		drv_xe_mmio_write32(mmio, XE_REG_CRYPTO_ENABLE, 0U);
		drv_xe_mmio_write32(mmio, XE_REG_CRYPTO_MASK, 0xffffffffU);
	}

	/* Turns off and masks the power management and GuC banks of both GTs. */
	drv_xe_mmio_write32(mmio, XE_REG_POWER_ENABLE, 0U);
	drv_xe_mmio_write32(mmio, XE_REG_POWER_MASK, 0xffffffffU);
	drv_xe_mmio_write32(mmio, XE_REG_GUC_ENABLE, 0U);
	drv_xe_mmio_write32(mmio, XE_REG_GUC_MASK, 0xffffffffU);

	/* Turns off the power unit's and the miscellaneous unit's blocks. */
	xe_irq_block_reset(mmio, XE_REG_POWER_UNIT_BLOCK);
	xe_irq_block_reset(mmio, XE_REG_MISC_UNIT_BLOCK);

	/* Clears the graphics master last, so nothing below it latches it again. */
	drv_xe_mmio_write32(mmio, XE_REG_GRAPHICS_INTERRUPT, 0xffffffffU);

	spin_unlock_irqrestore(&device->interrupt_lock, enabled);
}

/*
 * Masks, turns off and clears one unit's interrupt block.  The identity
 * register can hold two events, so it is cleared twice.
 */
static void
xe_irq_block_reset(
	const struct xe_mmio *mmio,
	uint32_t block)
{
	/* Masks the block and reads the mask back so the write has landed. */
	drv_xe_mmio_write32(mmio, block + XE_BLOCK_MASK, 0xffffffffU);
	(void)drv_xe_mmio_read32(mmio, block + XE_BLOCK_MASK);

	/* Turns the block off. */
	drv_xe_mmio_write32(mmio, block + XE_BLOCK_ENABLE, 0U);

	/* Clears the identities, both queued events. */
	drv_xe_mmio_write32(mmio, block + XE_BLOCK_IDENTITY, 0xffffffffU);
	(void)drv_xe_mmio_read32(mmio, block + XE_BLOCK_IDENTITY);
	drv_xe_mmio_write32(mmio, block + XE_BLOCK_IDENTITY, 0xffffffffU);
	(void)drv_xe_mmio_read32(mmio, block + XE_BLOCK_IDENTITY);
}

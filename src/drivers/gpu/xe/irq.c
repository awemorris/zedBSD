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
 *
 * The device raises one message interrupt.  The handler turns the tile
 * master off, acknowledges the graphics master and each GT bank it names,
 * asks each pending bank bit for the identity of its source, and turns the
 * tile master back on; a source still pending then raises a new message.
 * A GuC that wrote to its GuC-to-host ring wakes its GT's receiver thread,
 * and an engine's user interrupt retires its finished jobs, once the lock
 * is dropped.  Every other source stays masked.
 */

#include "xe.h"
#include "regs.h"
#include <kern/klog.h>

#include <uapi/errno.h>

/*
 * How many reads of a bank's identity register the handler makes before
 * it gives up waiting for the identity to become valid.  The handler runs
 * in interrupt context and must not sleep; a register read takes about a
 * microsecond, which makes this about the 100 microseconds the hardware is
 * given.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_irq.c
 * (gt_engine_identity(): the wait of about 100 microseconds).
 */
#define XE_IRQ_IDENTITY_READS		100U

/* Which GuC an identity named: the primary GT's, the media GT's. */
#define XE_IRQ_GUC_PRIMARY		0x1U
#define XE_IRQ_GUC_MEDIA		0x2U

/* The engine interrupt bits the driver takes (regs.h). */
#define XE_IRQ_ENGINE_BITS		(XE_IRQ_ENGINE_USER | XE_IRQ_ENGINE_NOTIFY)

/* The most engines one interrupt retires jobs of. */
#define XE_IRQ_ENGINES_MAX		64U

/*
 * The engines one interrupt named, collected while the interrupt lock is
 * held and served once it is dropped.
 */
struct xe_irq_engines {
	struct xe_engine *engines[XE_IRQ_ENGINES_MAX];
	unsigned count;
};

static int xe_irq_handler(void *argument);
static unsigned xe_irq_bank(struct xe_device *device, const struct xe_mmio *mmio, unsigned bank, struct xe_irq_engines *engines);
static uint32_t xe_irq_identity(struct xe_device *device, const struct xe_mmio *mmio, unsigned bank, unsigned bit);
static unsigned xe_irq_route(struct xe_device *device, uint32_t identity, struct xe_irq_engines *engines);
static void xe_irq_block_reset(const struct xe_mmio *mmio, uint32_t block);
static void xe_irq_master_on(struct xe_device *device);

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
 * Takes the device's message interrupt, attaches the handler and turns the
 * tile master on.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_irq.c
 * (xe_irq_install(), xe_irq_postinstall(), dg1_intr_enable()).
 */
int
drv_xe_irq_install(
	struct xe_device *device)
{
	int error;

	/* Takes one message interrupt; the device has no other kind the driver uses. */
	device->irq_count = 0U;
	error = drv_pci_device_allocate_irqs(device->pci, DRV_PCI_IRQ_ALLOW_MSI, 1U, 1U, &device->irq, &device->irq_count);
	if (device->irq_count != 0U)
		device->irq_allocated = 1U;

	if (error != 0)
		return error;

	if (device->irq_count != 1U || device->irq.type != DRV_PCI_IRQ_MSI)
		return EIO;

	/* Attaches the handler to the message. */
	error = drv_pci_device_establish_irq(device->pci, &device->irq, xe_irq_handler, device, "xe", &device->irq_cookie);
	if (error != 0)
		return error;

	device->irq_established = 1U;

	/* Turns the tile master on; every source below it is still masked. */
	xe_irq_master_on(device);

	/* Succeeded: the handler serves the sources that are unmasked. */
	return 0;
}

/*
 * Turns every source and the masters off and gives the interrupt back.
 */
void
drv_xe_irq_uninstall(
	struct xe_device *device)
{
	unsigned long enabled;
	int error;

	/* Keeps a handler that still runs from turning the tile master back on. */
	enabled = spin_lock_irqsave(&device->interrupt_lock);

	device->interrupts_on = 0U;

	spin_unlock_irqrestore(&device->interrupt_lock, enabled);

	/* Turns every source and the masters off. */
	drv_xe_irq_reset(device);

	/* Detaches the handler, which waits for one still running. */
	if (device->irq_established != 0U) {
		error = drv_pci_device_disestablish_irq_checked(device->pci, device->irq_cookie);
		if (error != 0) {
			kern_logf("xe: device 8086:%04x: the interrupt handler could not be detached: %d\n",
			    (unsigned)device->product,
			    error);
			return;
		}

		device->irq_cookie = NULL;
		device->irq_established = 0U;
	}

	/* Gives the message back once no handler can run. */
	if (device->irq_allocated != 0U) {
		drv_pci_device_free_irqs(device->pci, &device->irq, device->irq_count);
		device->irq_count = 0U;
		device->irq_allocated = 0U;
	}
}

/*
 * Lets a GT's GuC interrupt the host when it writes to its GuC-to-host
 * ring.  Both GuCs share the enable bit; each has its own mask bits, so
 * the mask is changed by a read-modify-write under the lock.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (guc_enable_irq()).
 */
void
drv_xe_irq_guc_enable(
	struct xe_gt *gt)
{
	struct xe_device *device;
	const struct xe_mmio *mmio;
	uint32_t mask;
	unsigned shift;
	unsigned long enabled;

	device = gt->device;
	mmio = &device->gts[XE_GT_PRIMARY].mmio;

	/* The GT's own field of the mask register. */
	shift = XE_GUC_MASK_PRIMARY_SHIFT;
	if (gt->index == XE_GT_MEDIA)
		shift = XE_GUC_MASK_MEDIA_SHIFT;

	/* Enables the GuCs' ring interrupt and unmasks this GuC's. */
	enabled = spin_lock_irqsave(&device->interrupt_lock);

	drv_xe_mmio_write32(mmio, XE_REG_GUC_ENABLE, XE_GUC_ENABLE_RECEIVE);
	mask = drv_xe_mmio_read32(mmio, XE_REG_GUC_MASK);
	mask &= ~((uint32_t)XE_GUC_INTERRUPT_RECEIVE << shift);
	drv_xe_mmio_write32(mmio, XE_REG_GUC_MASK, mask);

	spin_unlock_irqrestore(&device->interrupt_lock, enabled);
}

/*
 * Lets each engine of a GT interrupt the host when a job of it is done:
 * the class registers of the GT's engines enabled, and the GT's engines'
 * fields unmasked.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_irq.c
 * (xe_irq_enable_hwe()).
 */
void
drv_xe_irq_engines_enable(
	struct xe_gt *gt)
{
	struct xe_device *device;
	const struct xe_mmio *mmio;
	uint32_t both;
	uint32_t upper;
	uint64_t copy;
	uint64_t compute;
	unsigned long enabled;

	device = gt->device;
	mmio = &device->gts[XE_GT_PRIMARY].mmio;
	both = ((uint32_t)XE_IRQ_ENGINE_BITS << 16) | XE_IRQ_ENGINE_BITS;
	upper = (uint32_t)XE_IRQ_ENGINE_BITS << 16;
	copy = gt->engine_mask & ((((uint64_t)XE_ENGINE_BIT(XE_ENGINE_COPY8 - XE_ENGINE_COPY0 + 1U)) - 1U) << XE_ENGINE_COPY0);
	compute = gt->engine_mask & ((((uint64_t)XE_ENGINE_BIT(XE_ENGINE_COMPUTE_COUNT)) - 1U) << XE_ENGINE_COMPUTE0);

	/* Changes the shared registers one writer at a time. */
	enabled = spin_lock_irqsave(&device->interrupt_lock);

	/* The primary GT's render, copy and compute engines. */
	if (gt->graphics != NULL) {
		drv_xe_mmio_write32(mmio, XE_REG_RENDER_COPY_ENABLE, both);
		if (compute != 0U)
			drv_xe_mmio_write32(mmio, XE_REG_COMPUTE_ENABLE, upper);

		drv_xe_mmio_write32(mmio, XE_REG_RENDER_MASK, ~upper);
		drv_xe_mmio_write32(mmio, XE_REG_COPY_MASK, ~upper);
		if ((copy & (XE_ENGINE_BIT(XE_ENGINE_COPY0 + 7U) | XE_ENGINE_BIT(XE_ENGINE_COPY8))) != 0U)
			drv_xe_mmio_write32(mmio, XE_REG_COPY_7_8_MASK, ~both);
		if ((compute & (XE_ENGINE_BIT(XE_ENGINE_COMPUTE0) | XE_ENGINE_BIT(XE_ENGINE_COMPUTE0 + 1U))) != 0U)
			drv_xe_mmio_write32(mmio, XE_REG_COMPUTE_0_1_MASK, ~both);
		if ((compute & (XE_ENGINE_BIT(XE_ENGINE_COMPUTE0 + 2U) | XE_ENGINE_BIT(XE_ENGINE_COMPUTE0 + 3U))) != 0U)
			drv_xe_mmio_write32(mmio, XE_REG_COMPUTE_2_3_MASK, ~both);
	}

	/* The media GT's video and enhancement engines. */
	if (gt->media != NULL) {
		drv_xe_mmio_write32(mmio, XE_REG_VIDEO_ENHANCE_ENABLE, both);
		drv_xe_mmio_write32(mmio, XE_REG_VIDEO_0_1_MASK, ~both);
		drv_xe_mmio_write32(mmio, XE_REG_VIDEO_2_3_MASK, ~both);
		drv_xe_mmio_write32(mmio, XE_REG_ENHANCE_0_1_MASK, ~both);
	}

	spin_unlock_irqrestore(&device->interrupt_lock, enabled);
}

/*
 * Serves the device's message interrupt: returns 1 when the device raised
 * it, 0 when the tile master had nothing.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_irq.c
 * (dg1_irq_handler(), dg1_intr_disable(), dg1_intr_enable(),
 * gt_irq_handler()).
 */
static int
xe_irq_handler(
	void *argument)
{
	struct xe_irq_engines engines;
	struct xe_device *device;
	const struct xe_mmio *mmio;
	uint32_t tile;
	uint32_t graphics;
	unsigned gucs;
	unsigned bank;
	unsigned index;
	unsigned long enabled;

	device = argument;
	mmio = &device->gts[XE_GT_PRIMARY].mmio;
	engines.count = 0U;

	/* Reads and acknowledges the masters with the tile master off. */
	enabled = spin_lock_irqsave(&device->interrupt_lock);

	/* A device whose interrupts are being given back raised nothing the driver serves. */
	if (device->interrupts_on == 0U) {
		spin_unlock_irqrestore(&device->interrupt_lock, enabled);
		return 0;
	}

	/* Turns the tile master off and reads what it latched; nothing latched is not this device's. */
	drv_xe_mmio_write32(mmio, XE_REG_TILE_INTERRUPT, 0U);
	tile = drv_xe_mmio_read32(mmio, XE_REG_TILE_INTERRUPT);
	if (tile == 0U) {
		drv_xe_mmio_write32(mmio, XE_REG_TILE_INTERRUPT, XE_TILE_INTERRUPT_ON);
		spin_unlock_irqrestore(&device->interrupt_lock, enabled);
		return 0;
	}

	drv_xe_mmio_write32(mmio, XE_REG_TILE_INTERRUPT, tile);
	device->irq_served++;

	/* The tile's graphics master names the GT banks with something pending. */
	gucs = 0U;
	if ((tile & XE_TILE_INTERRUPT_TILE0) != 0U) {
		graphics = drv_xe_mmio_read32(mmio, XE_REG_GRAPHICS_INTERRUPT);

		/* A master of all ones is a device that fell off the bus: it stays off. */
		if (graphics == 0xffffffffU) {
			spin_unlock_irqrestore(&device->interrupt_lock, enabled);
			return 1;
		}

		drv_xe_mmio_write32(mmio, XE_REG_GRAPHICS_INTERRUPT, graphics);

		/* Serves each bank the master names. */
		for (bank = 0U; bank < XE_GT_BANK_COUNT; bank++) {
			if ((graphics & XE_GRAPHICS_INTERRUPT_BANKS & (1U << bank)) != 0U)
				gucs |= xe_irq_bank(device, mmio, bank, &engines);
		}
	}

	/* Turns the tile master back on; a source still pending raises a new message. */
	drv_xe_mmio_write32(mmio, XE_REG_TILE_INTERRUPT, XE_TILE_INTERRUPT_ON);

	spin_unlock_irqrestore(&device->interrupt_lock, enabled);

	/* Wakes the receivers of the GuCs that wrote to their rings. */
	if ((gucs & XE_IRQ_GUC_PRIMARY) != 0U)
		drv_xe_ct_interrupt(&device->gts[XE_GT_PRIMARY]);
	if ((gucs & XE_IRQ_GUC_MEDIA) != 0U)
		drv_xe_ct_interrupt(&device->gts[XE_GT_MEDIA]);

	/* Retires the finished jobs of the engines whose user interrupt came. */
	for (index = 0U; index < engines.count; index++)
		drv_xe_engine_interrupt(engines.engines[index]);

	/* The device raised the interrupt. */
	return 1;
}

/*
 * Serves one GT bank: reads the identity of every pending source, clears
 * the bank, collects the engines whose jobs finished, and reports which
 * GuCs wrote to their rings.  The caller holds the interrupt lock.
 */
static unsigned
xe_irq_bank(
	struct xe_device *device,
	const struct xe_mmio *mmio,
	unsigned bank,
	struct xe_irq_engines *engines)
{
	uint32_t identities[32];
	uint32_t pending;
	unsigned gucs;
	unsigned bit;

	/* Asks each pending source's identity, before the bank is cleared. */
	pending = drv_xe_mmio_read32(mmio, XE_REG_GT_BANK + bank * 4U);
	for (bit = 0U; bit < 32U; bit++) {
		identities[bit] = 0U;
		if ((pending & (1U << bit)) != 0U)
			identities[bit] = xe_irq_identity(device, mmio, bank, bit);
	}

	/* Clears the bank's bits once every identity behind them was taken. */
	drv_xe_mmio_write32(mmio, XE_REG_GT_BANK + bank * 4U, pending);

	/* Routes each identity. */
	gucs = 0U;
	for (bit = 0U; bit < 32U; bit++) {
		if ((pending & (1U << bit)) != 0U)
			gucs |= xe_irq_route(device, identities[bit], engines);
	}

	/* The GuCs that wrote to their rings. */
	return gucs;
}

/*
 * Asks a bank for the identity behind one of its bits, waits a bounded
 * number of reads for it to become valid and acknowledges it.  Returns the
 * identity, or 0 when it never became valid.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_irq.c
 * (gt_engine_identity()).
 */
static uint32_t
xe_irq_identity(
	struct xe_device *device,
	const struct xe_mmio *mmio,
	unsigned bank,
	unsigned bit)
{
	uint32_t identity;
	unsigned reads;

	/* Selects the bit. */
	drv_xe_mmio_write32(mmio, XE_REG_GT_SELECTOR + bank * 4U, 1U << bit);

	/* Reads the identity until it is valid, a bounded number of times. */
	identity = 0U;
	for (reads = 0U; reads < XE_IRQ_IDENTITY_READS; reads++) {
		identity = drv_xe_mmio_read32(mmio, XE_REG_GT_IDENTITY + bank * 4U);
		if ((identity & XE_IDENTITY_VALID) != 0U)
			break;
	}

	/* An identity that never became valid names nothing. */
	if ((identity & XE_IDENTITY_VALID) == 0U) {
		device->irq_strays++;
		return 0U;
	}

	/* Writes the identity back to acknowledge it. */
	drv_xe_mmio_write32(mmio, XE_REG_GT_IDENTITY + bank * 4U, identity);

	/* Succeeded: the source's class, instance and interrupt bits. */
	return identity;
}

/*
 * Says which GuC, if any, an identity names as having written to its
 * GuC-to-host ring, and collects the engine an identity names as having
 * finished a job (a video or enhancement engine is the media GT's, any
 * other the primary GT's).  Every other source is masked, so another
 * identity is counted as a stray.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_irq.c
 * (gt_irq_handler(), pick_engine_gt(), gt_other_irq_handler()) and
 * drivers/gpu/drm/xe/xe_guc.c (xe_guc_irq_handler()).
 */
static unsigned
xe_irq_route(
	struct xe_device *device,
	uint32_t identity,
	struct xe_irq_engines *engines)
{
	struct xe_engine *engine;
	struct xe_gt *gt;
	unsigned source_class;
	unsigned instance;
	uint32_t bits;

	/* An identity that never became valid was counted already. */
	if (identity == 0U)
		return 0U;

	/* The source's class, instance and own interrupt bits. */
	source_class = (identity >> XE_IDENTITY_CLASS_SHIFT) & XE_IDENTITY_CLASS_MASK;
	instance = (identity >> XE_IDENTITY_INSTANCE_SHIFT) & XE_IDENTITY_INSTANCE_MASK;
	bits = identity & XE_IDENTITY_BITS_MASK;

	/* A GuC that wrote to its ring: the primary GT's, or the media GT's. */
	if (source_class == XE_IDENTITY_CLASS_OTHER && (bits & XE_GUC_INTERRUPT_RECEIVE) != 0U) {
		if (instance == XE_IDENTITY_GUC_PRIMARY)
			return XE_IRQ_GUC_PRIMARY;
		if (instance == XE_IDENTITY_GUC_MEDIA)
			return XE_IRQ_GUC_MEDIA;
	}

	/* An engine that finished a job, on the GT its class lives in. */
	if (source_class != XE_IDENTITY_CLASS_OTHER && (bits & XE_IRQ_ENGINE_BITS) != 0U) {
		gt = &device->gts[XE_GT_PRIMARY];
		if (source_class == XE_HW_CLASS_VIDEO || source_class == XE_HW_CLASS_ENHANCE)
			gt = &device->gts[XE_GT_MEDIA];

		engine = drv_xe_engine_find(gt, source_class, instance);
		if (engine != NULL && engines->count < XE_IRQ_ENGINES_MAX) {
			engines->engines[engines->count++] = engine;
			return 0U;
		}
	}

	/* Any other source is not one the driver unmasked. */
	device->irq_strays++;
	return 0U;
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

/*
 * Lets the handler turn the tile master back on and turns it on; every
 * source below it stays as it is.
 */
static void
xe_irq_master_on(
	struct xe_device *device)
{
	const struct xe_mmio *mmio;
	unsigned long enabled;

	mmio = &device->gts[XE_GT_PRIMARY].mmio;

	/* interrupts_on and the master change together, one writer at a time. */
	enabled = spin_lock_irqsave(&device->interrupt_lock);

	device->interrupts_on = 1U;
	drv_xe_mmio_write32(mmio, XE_REG_TILE_INTERRUPT, XE_TILE_INTERRUPT_ON);
	(void)drv_xe_mmio_read32(mmio, XE_REG_TILE_INTERRUPT);

	spin_unlock_irqrestore(&device->interrupt_lock, enabled);
}

/*
 * ==== The sleep ====
 */

/*
 * Turns the tile master back on after a sleep, as the install did once the
 * handler was attached.  The sources below it are the GuC's and the
 * engines', which their GuC start unmasks.
 */
int
drv_xe_irq_rearm(
	struct xe_device *device)
{
	/* A master with no handler attached raises an interrupt nobody serves. */
	if (device->irq_established == 0U)
		return ENODEV;

	xe_irq_master_on(device);

	/* Succeeded: the handler serves the sources that are unmasked. */
	return 0;
}

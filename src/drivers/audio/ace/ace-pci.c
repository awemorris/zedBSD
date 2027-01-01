/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PCI entry of the Intel ACE audio driver.
 *
 * The driver binds to the audio controller of the Lunar Lake platform in the
 * mode in which the firmware does not run on the DSP.  Playback and recording
 * go through the controller's DMA streams to a CS42L43 codec on a SoundWire
 * link, which in turn feeds two CS35L56 speaker amplifiers over its SPI
 * master.  The modules are:
 *
 *   ace-pci       PCI attach, detach, suspend, resume, interrupts, worker
 *   ace-setup     the worker's step machine and the readiness wait
 *   ace-audio     the audio framework operations and stream parking
 *   ace-stream    the controller's DMA streams
 *   ace-ctrl      controller reset, link power, interrupt enables
 *   ace-caps      capability list and multiple-link capability
 *   ace-sdwshim   the platform's SoundWire block
 *   ace-acpi      ACPI properties (ace-dsd parses _DSD, ace-nhlt the table)
 *   ace-fw        firmware files
 *   ace-fn        the tables of the codec and amplifier drivers
 *   sdw-cdns      the SoundWire manager
 *   sdw-bus       the SoundWire bus (sdw-cmd, sdw-alloc, sdw-port)
 *   cs42l43       the codec (cs42l43-seq, cs42l43-spi)
 *   cs35l56       the amplifiers (cs35l56-cal, cs35l56-wmfw)
 *
 * The driver's private header ace-internal.h defines the controller and the
 * lock order.
 *
 * This file holds the register port over the mapped window, the interrupt
 * handler, the worker thread's creation and stop, the hardware steps that
 * attach, resume and the worker's restart share, and the attach, detach,
 * suspend and resume entry points.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/acpi/acpi.h>
#include <drivers/audio/audio.h>
#include <drivers/audio/pci-ace.h>
#include <drivers/pci/pci.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/sched-priority.h>
#include <drivers/kapi/thread.h>
#include <uapi/errno.h>

#include "ace-fn.h"
#include "ace-internal.h"
#include "ace-regs.h"

/* The vendor of the controllers the driver binds to: Intel. */
#define ACE_PCI_VENDOR		0x8086U

/*
 * The class of a controller that has the DSP's interface: audio, other
 * (base class 4, subclass 1, programming interface 0).  A controller in the
 * class of a High Definition Audio function (0x0403xx) is left to that
 * driver.
 */
#define ACE_PCI_CLASS		0x040100U
#define ACE_PCI_CLASS_MASK	0xFFFFFFU

/* How long suspend waits for the worker to go quiet, and detach for it to end. */
#define ACE_QUIESCE_MS		2000U
#define ACE_WORKER_STOP_MS	2000U

/* How long shutdown waits for the worker to end. */
#define ACE_SHUTDOWN_WORKER_MS	500U

/* The number of NHLT endpoints the log lists. */
#define ACE_NHLT_LOG_MAX	16U

/* The link type of a digital-microphone endpoint and the direction of a capture one. */
#define ACE_NHLT_LINK_PDM	2U
#define ACE_NHLT_DIR_CAPTURE	1U

/* The data port of the codec that carries playback. */
#define ACE_PCI_PLAYBACK_PORT	5U

/* The stream index of a direction that has no stream yet. */
#define ACE_STREAM_NONE		0xFFFFFFFFU

/* The most links of the multiple-link capability that carry SoundWire. */
#define ACE_SDW_LINKS_MAX	4U

/* The streams a controller's interrupt status can name. */
#define ACE_STREAM_BITS		30U

/*
 * The functions the driver binds to, with the generation of each in the
 * driver data.
 *
 * The table lives as long as the driver is registered.  The first row is the
 * Lunar Lake controller.
 */
static const struct drv_pci_id ace_ids[] = {
	{
		ACE_PCI_VENDOR, 0xA828U,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		ACE_PCI_CLASS, ACE_PCI_CLASS_MASK,
		ACE_GEN_2
	},
	{
		ACE_PCI_VENDOR, 0xE428U,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		ACE_PCI_CLASS, ACE_PCI_CLASS_MASK,
		ACE_GEN_3
	},
	{
		ACE_PCI_VENDOR, 0xE328U,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		ACE_PCI_CLASS, ACE_PCI_CLASS_MASK,
		ACE_GEN_3
	},
	{
		ACE_PCI_VENDOR, 0x4D28U,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		ACE_PCI_CLASS, ACE_PCI_CLASS_MASK,
		ACE_GEN_3
	},
	{
		ACE_PCI_VENDOR, 0x7E28U,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		ACE_PCI_CLASS, ACE_PCI_CLASS_MASK,
		ACE_GEN_1
	},
	{
		ACE_PCI_VENDOR, 0x7728U,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		ACE_PCI_CLASS, ACE_PCI_CLASS_MASK,
		ACE_GEN_1
	},
	{
		ACE_PCI_VENDOR, 0x7F50U,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		ACE_PCI_CLASS, ACE_PCI_CLASS_MASK,
		ACE_GEN_1
	}
};

/* Forward declarations of the static functions. */
static int ace_pci_match(struct drv_pci_device *device, const struct drv_pci_id *id);
static int ace_pci_attach(struct drv_pci_device *device, const struct drv_pci_id *id);
static int ace_pci_detach(struct drv_pci_device *device, unsigned flags);
static void ace_pci_shutdown(struct drv_pci_device *device);
static int ace_pci_suspend(struct drv_pci_device *device);
static int ace_pci_resume(struct drv_pci_device *device);
static int ace_pci_interrupt(void *argument);
static void ace_pci_worker(void *argument);
static void ace_pci_trouble(void *context, unsigned dev_num);
static volatile uint8_t *ace_pci_address(struct ace_controller *ctl, uint32_t offset, unsigned width);
static uint8_t ace_pci_read8(void *context, uint32_t offset);
static void ace_pci_write8(void *context, uint32_t offset, uint8_t value);
static uint16_t ace_pci_read16(void *context, uint32_t offset);
static void ace_pci_write16(void *context, uint32_t offset, uint16_t value);
static uint32_t ace_pci_read32(void *context, uint32_t offset);
static void ace_pci_write32(void *context, uint32_t offset, uint32_t value);
static void ace_pci_update_shared32(void *context, uint32_t offset, uint32_t mask, uint32_t value);
static void ace_pci_spin_us(void *context, unsigned microseconds);
static void ace_pci_sleep_us(void *context, unsigned microseconds);
static uint64_t ace_pci_now_us(void *context);
static int ace_pci_worker_start(struct ace_controller *ctl);
static int ace_pci_worker_stop(struct ace_controller *ctl, unsigned timeout_ms);
static void ace_pci_state(struct ace_controller *ctl, enum ace_ctl_state state);
static const char *ace_pci_state_name(enum ace_ctl_state state);
static int ace_pci_controller_start(struct ace_controller *ctl, const char **stage);
static int ace_pci_link_start(struct ace_controller *ctl, const char **stage);
static void ace_pci_controller_hold(struct ace_controller *ctl);
static int ace_pci_start(struct ace_controller *ctl, const char **stage);
static int ace_pci_map(struct ace_controller *ctl, const char **stage);
static int ace_pci_discover(struct ace_controller *ctl, const char **stage);
static int ace_pci_links_select(struct ace_controller *ctl, unsigned sublinks);
static const struct ace_fn_codec_entry *ace_pci_codec_entry(uint64_t adr_value, struct sdw_adr *adr);
static int ace_pci_fn_create(struct ace_controller *ctl);
static int ace_pci_fn_create_one(struct ace_controller *ctl, unsigned link, unsigned index);
static void ace_pci_fn_free(struct ace_controller *ctl);
static void ace_pci_codec_power_off(struct ace_controller *ctl);
static int ace_pci_irq_start(struct ace_controller *ctl, const char **stage);
static int ace_pci_streams_init(struct ace_controller *ctl);
static void ace_pci_streams_put(struct ace_controller *ctl);
static void ace_pci_log_identity(struct ace_controller *ctl);
static void ace_pci_log_caps(const struct ace_caps *caps);
static void ace_pci_log_nhlt(struct ace_controller *ctl);
static unsigned ace_pci_nhlt_has_dmic(const struct ace_nhlt_endpoint *eps, unsigned count);
static void ace_pci_hex_text(char *text, uint32_t value);
static int ace_pci_release(struct ace_controller *ctl, const char **reason);
static void ace_pci_step(struct ace_controller *ctl, enum ace_ctl_state state);
static void ace_pci_log_links(const struct ace_controller *ctl);

/*
 * The driver's registration record.
 *
 * It is handed to the PCI core once and stays registered for the life of the
 * system.
 */
static struct drv_pci_driver ace_driver = {
	"ace",
	ace_ids,
	sizeof(ace_ids) / sizeof(ace_ids[0]),
	ace_pci_match,
	ace_pci_attach,
	ace_pci_detach,
	ace_pci_shutdown,
	ace_pci_suspend,
	ace_pci_resume,
	{ 0, 0, 0, 0 }
};

/*
 * Registers the driver with the PCI core.
 */
int
drv_pci_ace_driver_register(void)
{
	int error;

	/* Hands the driver's record to the PCI core. */
	error = drv_pci_driver_register(&ace_driver);
	if (error != 0)
		return error;

	/* Succeeded: the core offers matching functions to the driver. */
	return 0;
}

/*
 * Stops the worker, releases the interrupt and the hardware and gives the
 * controller back to the PCI core.
 */
static int
ace_pci_detach(
	struct drv_pci_device *device,
	unsigned flags)
{
	struct ace_controller *ctl;
	const char *reason;
	int error;

	/* The PCI core has already applied its detach policy. */
	(void)flags;

	/* A failed attach may already have released everything. */
	ctl = drv_pci_device_driver_data(device);
	if (ctl == NULL)
		return 0;

	/*
	 * Marks the detach, so no node is published and the link interrupt is
	 * not enabled again while the worker winds down.
	 */
	mutex_lock(&ctl->ctl_mutex);

	ace_pci_flags_update(ctl, ACE_FLAG_DETACHING, 0);
	waitq_wake_all(&ctl->ready_wq);

	/*
	 * Removes the device node once.  A node that is still open stays, and
	 * then nothing is stopped: the marker is dropped and the waiters are
	 * woken, so the controller goes on as it was.
	 */
	error = ace_audio_withdraw(ctl);
	if (error != 0) {
		ace_pci_flags_update(ctl, 0, ACE_FLAG_DETACHING);
		waitq_wake_all(&ctl->ready_wq);

		mutex_unlock(&ctl->ctl_mutex);

		kern_logf("ace: detach busy: unregister\n");

		return error;
	}

	ace_pci_state(ctl, ACE_STATE_STOPPING);

	mutex_unlock(&ctl->ctl_mutex);

	/* Stops the worker, the codec, the interrupt and the hardware in order. */
	reason = "";
	error = ace_pci_release(ctl, &reason);
	if (error != 0) {
		/*
		 * The controller stays bound: the worker or the interrupt
		 * would not go, so nothing that they use is returned.  The
		 * marker is dropped so suspend and a later detach can try
		 * again.
		 */
		kern_logf("ace: detach busy: %s\n", reason);

		mutex_lock(&ctl->ctl_mutex);

		ace_pci_flags_update(ctl, 0, ACE_FLAG_DETACHING);
		ace_pci_state(ctl, ACE_STATE_DETACH_FAILED);

		mutex_unlock(&ctl->ctl_mutex);

		return error;
	}

	/* Removes the PCI core's pointer before the controller is freed. */
	error = drv_pci_device_set_driver_data(device, NULL);
	if (error != 0)
		return error;

	ace_pci_fn_free(ctl);
	kern_free(ctl);

	/* Succeeded: the PCI core may clear the binding. */
	return 0;
}

/*
 * Suspends the controller: the worker goes quiet, the codec and the link are
 * powered down and the controller is held in reset.
 */
static int
ace_pci_suspend(
	struct drv_pci_device *device)
{
	struct ace_controller *ctl;
	enum ace_ctl_state state;
	unsigned index;
	unsigned flags;
	int error;

	/* A controller that is not bound has nothing to suspend. */
	ctl = drv_pci_device_driver_data(device);
	if (ctl == NULL)
		return 0;

	/* A detach in progress must not be put to sleep. */
	flags = ace_pci_flags(ctl);
	if ((flags & ACE_FLAG_DETACHING) != 0U) {
		kern_logf("ace: suspend busy at detach\n");

		return EBUSY;
	}

	/*
	 * Asks the worker to leave its job and go quiet.  The controller's
	 * mutex is not held, because the worker may need it to finish.
	 */
	error = ace_setup_quiesce(ctl, ACE_QUIESCE_MS);
	if (error != 0) {
		/*
		 * The worker did not go quiet in time.  Nothing was stopped,
		 * so the controller goes on as it was, and the system's
		 * suspend does not proceed.
		 */
		mutex_lock(&ctl->ctl_mutex);

		state = ctl->state;
		ace_setup_unquiesce(ctl, ACE_JOB_NONE);

		mutex_unlock(&ctl->ctl_mutex);

		kern_logf("ace: suspend busy at %s\n", ace_pci_state_name(state));

		return EBUSY;
	}

	/*
	 * Decides what resume starts again, then powers the hardware down.  The
	 * worker is quiet, so nothing else touches the hardware.
	 */
	mutex_lock(&ctl->ctl_mutex);

	ctl->resume_job = ACE_RESUME_SETUP;
	if (ctl->published != 0U)
		ctl->resume_job = ACE_RESUME_REBUILD;

	/*
	 * Puts the streams aside while the link and the codec still answer: a
	 * running stream stalls, a prepared one is undone, and the amplifiers
	 * that play are paused.  A stream whose DMA does not stop breaks the
	 * controller, which the check below sees.
	 */
	ace_audio_park(ctl, ACE_PARK_SUSPEND);

	/* No amplifier serves audio until the rebuild sets it up again. */
	ctl->amp_ready = 0;
	ctl->amp_held = 0;

	/* The amplifiers and the codec are only reachable while the link is on. */
	flags = ace_pci_flags(ctl);
	if ((flags & ACE_FLAG_LINK_ON) != 0U) {
		/* The amplifiers settle before the codec's clock that feeds them goes. */
		for (index = 0;
		     index < ctl->amp_slots;
		     index++) {
			if (ctl->amps[index].ops == NULL)
				continue;

			mutex_lock(&ctl->amp_mutex);

			error = ctl->amps[index].ops->suspend(ctl->amps[index].priv);

			mutex_unlock(&ctl->amp_mutex);

			if (error != 0)
				kern_logf("ace: amp %u suspend failed: %d\n", index, error);
		}

		ace_pci_codec_power_off(ctl);
	}

	/* Stops the manager, the link and the controller. */
	ace_pci_hw_down(ctl);
	ace_pci_state(ctl, ACE_STATE_SUSPENDED);

	mutex_unlock(&ctl->ctl_mutex);

	/* Succeeded: the controller is asleep. */
	return 0;
}

/*
 * Resumes the controller: brings the controller and the link up again and
 * asks the worker to run the job that suspend chose.
 *
 * A failure of the hardware is not reported: the worker retries.
 */
static int
ace_pci_resume(
	struct drv_pci_device *device)
{
	struct ace_controller *ctl;
	const char *stage;
	int error;

	/* A controller that is not bound has nothing to resume. */
	ctl = drv_pci_device_driver_data(device);
	if (ctl == NULL)
		return 0;

	/* Brings the controller out of reset and starts the link and the manager. */
	stage = "bring-up";
	error = ace_pci_hw_up(ctl, &stage);

	mutex_lock(&ctl->ctl_mutex);

	/* A new resume gets all its restart attempts. */
	ctl->setup.restart_attempt = 0;

	if (error == 0) {
		/* Starts the job from the beginning of what it needs. */
		if (ctl->resume_job == ACE_RESUME_REBUILD) {
			ace_pci_state(ctl, ACE_STATE_REBUILDING);
			ace_setup_unquiesce(ctl, ACE_JOB_REBUILD);
		} else {
			ace_pci_state(ctl, ACE_STATE_LINK_UP);
			ace_setup_unquiesce(ctl, ACE_JOB_SETUP);
		}
	} else {
		/*
		 * Stops the hardware again and leaves the retries to the
		 * worker, which has time to wait.  The failure is not reported
		 * to the PCI core, which cannot retry a resume.
		 */
		ace_pci_hw_down(ctl);
		ace_pci_state(ctl, ACE_STATE_RESTARTING);
		ace_setup_unquiesce(ctl, ACE_JOB_RESTART);

		kern_logf("ace: resume deferred at %s: %d\n", stage, error);
	}

	mutex_unlock(&ctl->ctl_mutex);

	/* Succeeded: the worker carries on from here. */
	return 0;
}

/*
 * Quiets the controller before a reset or a power off.
 *
 * It is called with the system going down and finishes within a second:
 * the worker is asked to stop and waited for a short time; when it ended and
 * the controller's mutex is free the codec is muted and the streams are
 * stopped; then, whatever happened, the interrupts are masked, the manager is
 * stopped when its lock is free and the link is powered down.  A step whose
 * lock cannot be taken at once is skipped, because the reset that follows
 * stops the hardware anyway.
 */
static void
ace_pci_shutdown(
	struct drv_pci_device *device)
{
	struct ace_controller *ctl;
	unsigned flags;
	unsigned link;
	int error;

	/* A controller that is not bound has nothing to quiet. */
	ctl = drv_pci_device_driver_data(device);
	if (ctl == NULL)
		return;

	/*
	 * The worker may hold the codec's and the manager's locks, so the steps
	 * that wait for them are done only after it has ended.
	 */
	error = ace_pci_worker_stop(ctl, ACE_SHUTDOWN_WORKER_MS);
	if (error == 0 && mutex_trylock(&ctl->ctl_mutex) != 0) {
		flags = ace_pci_flags(ctl);

		/* The codec is muted first so the stop makes no click. */
		if ((flags & ACE_FLAG_LINK_ON) != 0U && ctl->fn_count != 0U)
			(void)ctl->fn[0].ops->mute(ctl->fn[0].priv, 1);

		/* The streams stop: the data ports, the DMA and the clock. */
		ace_audio_park(ctl, ACE_PARK_BROKEN);

		mutex_unlock(&ctl->ctl_mutex);
	}

	/* Masks the interrupts and powers the link down, whatever came before. */
	flags = ace_pci_flags(ctl);
	ace_pci_flags_update(ctl, 0, ACE_FLAG_LINK_ON);

	if ((flags & ACE_FLAG_CTRL_UP) != 0U)
		(void)ace_ctrl_irq_enable(&ctl->io, 0);

	if ((flags & ACE_FLAG_LINK_ON) != 0U) {
		ctl->io.update_shared32(ctl->io.context,
					ctl->sdw_link.link_offset + ACE_LINK_REG_LCTL,
					ACE_LCTL_INTEN,
					0);

		/* The managers' interrupts are masked only when their locks are free. */
		for (link = 0;
		     link < ACE_LINKS_MAX;
		     link++) {
			if ((ctl->link_mask & (1U << link)) == 0U)
				continue;

			if (mutex_trylock(&ctl->links[link].bus.lock) != 0) {
				sdw_cdns_stop(&ctl->links[link].cdns);

				mutex_unlock(&ctl->links[link].bus.lock);
			}
		}

		for (link = 0;
		     link < ACE_LINKS_MAX;
		     link++) {
			if ((ctl->link_mask & (1U << link)) == 0U)
				continue;

			error = ace_sdwshim_stop(&ctl->io, &ctl->links[link].shim, &ctl->acpi.links[link].props);
			if (error != 0)
				kern_logf("ace: link power down failed: %d\n", error);
		}
	}
}

/*
 * Handles the controller's interrupt.
 *
 * The handler runs in interrupt context and takes only irq_lock.  It
 * acknowledges the streams' status, counts the other sources and wakes the
 * worker for the link.  Returns nonzero when the controller raised something,
 * so a shared line can be offered to its other owners.
 */
static int
ace_pci_interrupt(
	void *argument)
{
	struct ace_controller *ctl;
	uint32_t status;
	uint32_t lctl;
	uint32_t lctl_offset;
	uint32_t bit;
	uint32_t stream_status;
	unsigned direction;
	unsigned handled;
	unsigned index;
	unsigned long irq_flags;

	ctl = argument;

	/* Reads which sources are raised; all ones means the device is gone. */
	status = ctl->io.read32(ctl->io.context, ACE_REG_INTSTS);
	if (status == 0U)
		return 0;
	if (status == 0xFFFFFFFFU)
		return 0;

	handled = 0;

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	/* Counts the global source, which the link interrupt arrives through. */
	if ((status & ACE_INTSTS_GIS) != 0U)
		ctl->counters.gis++;

	/* Acknowledges the status of each stream the driver owns. */
	for (direction = 0;
	     direction < ACE_DIRECTIONS;
	     direction++) {
		index = ctl->irq_index[direction];
		if (index >= ACE_STREAM_BITS)
			continue;

		bit = (uint32_t)1U << index;
		if ((status & bit) == 0U)
			continue;

		/* Reads the status byte and writes back the bits that were set. */
		stream_status = ctl->io.read8(ctl->io.context, ACE_STREAM_REG(index, ACE_SD_STS));
		ctl->io.write8(ctl->io.context, ACE_STREAM_REG(index, ACE_SD_STS), (uint8_t)(stream_status & ACE_SD_STS_EVENTS));
		handled = 1;

		/* A FIFO or descriptor error of a running stream is counted for the log. */
		if ((stream_status & (ACE_SD_STS_FIFOE | ACE_SD_STS_DESE)) != 0U &&
		    ctl->irq_running[direction] != 0U)
			ctl->counters.stream_errors[direction]++;

		/*
		 * A completed fragment of a running stream goes on to the
		 * framework, and is counted as the framework counts it: only
		 * the interrupts the framework is given.
		 */
		if ((stream_status & ACE_SD_STS_BCIS) != 0U && ctl->irq_running[direction] != 0U &&
		    ctl->irq_audio != NULL) {
			ctl->irq_frag_done[direction]++;
			if (ctl->irq_frag_done[direction] >= ctl->irq_fragments[direction])
				ctl->irq_frag_done[direction] = 0;
			drv_audio_interrupt(ctl->irq_audio, (int)direction);
		}
	}

	/* Acknowledges the codec status change, which nothing uses. */
	if ((status & ACE_INTSTS_CIS) != 0U) {
		stream_status = ctl->io.read16(ctl->io.context, ACE_REG_STATESTS);
		ctl->io.write16(ctl->io.context, ACE_REG_STATESTS, (uint16_t)stream_status);
		ctl->counters.cis++;
		handled = 1;
	}

	/*
	 * Looks at the link only while it is on.  A link interrupt is a level:
	 * the enable bit is dropped until the worker has served it.
	 */
	if ((ctl->flags & ACE_FLAG_LINK_ON) != 0U) {
		lctl_offset = ctl->sdw_link.link_offset + ACE_LINK_REG_LCTL;
		lctl = ctl->io.read32(ctl->io.context, lctl_offset);
		if ((lctl & ACE_LCTL_INTSTS) != 0U) {
			ctl->io.write32(ctl->io.context, lctl_offset, lctl & ~ACE_LCTL_INTEN);
			ctl->counters.sdw++;
			ctl->requests |= ACE_REQ_EVENT;
			waitq_wake_all(&ctl->worker_wq);
			handled = 1;
		}
	}

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Reports whether the controller raised anything the driver serves. */
	if (handled != 0U)
		return 1;

	/* The interrupt was not for the driver. */
	return 0;
}

/*
 * The worker thread: runs turns of the step machine until a stop is
 * requested.
 */
static void
ace_pci_worker(
	void *argument)
{
	struct ace_controller *ctl;
	unsigned requests;
	unsigned long irq_flags;

	ctl = argument;

	/* Runs one turn after another until the thread is asked to stop. */
	for (;;) {
		ace_setup_run(ctl);

		irq_flags = spin_lock_irqsave(&ctl->irq_lock);

		requests = ctl->requests;

		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

		if ((requests & ACE_REQ_STOP) != 0U)
			break;
	}
}

/*
 * Asks the worker to recover, from the bus layer's notice that three
 * commands in a row timed out.
 *
 * It may be called with the bus lock held, so it only raises a request.
 */
static void
ace_pci_trouble(
	void *context,
	unsigned dev_num)
{
	struct ace_controller *ctl;

	/* The number of the peripheral is not needed to ask for a recovery. */
	(void)dev_num;

	ctl = context;
	ace_setup_request(ctl, ACE_REQ_RECOVER);
}

/*
 * Says whether the driver binds to a function: an Intel audio controller of
 * the table whose class is the DSP's, not the High Definition Audio one.
 */
static int
ace_pci_match(
	struct drv_pci_device *device,
	const struct drv_pci_id *id)
{
	uint16_t vendor;
	uint16_t product;
	size_t index;

	/* The id table has already narrowed the candidates. */
	(void)id;

	vendor = drv_pci_device_vendor(device);
	product = drv_pci_device_product(device);
	if (vendor != ACE_PCI_VENDOR)
		return DRV_PCI_MATCH_NONE;

	/* A controller of the High Definition Audio class belongs to its own driver. */
	if (drv_pci_device_class(device) != ACE_PCI_CLASS)
		return DRV_PCI_MATCH_NONE;

	/* Looks the product up in the table. */
	for (index = 0;
	     index < sizeof(ace_ids) / sizeof(ace_ids[0]);
	     index++) {
		if (ace_ids[index].device == product)
			return DRV_PCI_MATCH_EXACT;
	}

	/* The product is not in the table. */
	return DRV_PCI_MATCH_NONE;
}

/*
 * Binds the driver to one controller and starts it.
 *
 * The synchronous part ends when the link is powered and the manager runs;
 * the worker finds and identifies the codec afterwards.
 */
static int
ace_pci_attach(
	struct drv_pci_device *device,
	const struct drv_pci_id *id)
{
	struct ace_controller *ctl;
	const char *stage;
	const char *reason;
	uint64_t started;
	unsigned index;
	int error;

	/*
	 * The first generation's SoundWire audio goes through the DSP, which
	 * needs its firmware: the driver does not bind, before it allocates or
	 * touches the hardware.
	 */
	if (id->driver_data == ACE_GEN_1) {
		kern_logf("ace: %04x:%04x is an ACE 1.x controller; its SoundWire audio needs the DSP firmware, not binding\n",
			  (unsigned)drv_pci_device_vendor(device),
			  (unsigned)drv_pci_device_product(device));

		return ENODEV;
	}

	/* Remembers when the attach began, for the log. */
	started = clock_ticks();

	/* Allocates the controller state. */
	ctl = kern_calloc(1U, sizeof(*ctl));
	if (ctl == NULL)
		return ENOMEM;

	ctl->pci = device;
	ctl->gen = (enum ace_gen)id->driver_data;

	/* No stream owns a bit of the interrupt status yet. */
	for (index = 0;
	     index < ACE_DIRECTIONS;
	     index++)
		ctl->irq_index[index] = ACE_STREAM_NONE;

	/* Makes the locks and the wait queues, and tells the tests which pairs go together. */
	(void)mutex_init(&ctl->ctl_mutex, LOCK_RANK_DEVICE, "ctl_mutex");
	(void)mutex_init(&ctl->amp_mutex, LOCK_RANK_DEVICE, "amp_mutex");
	spin_init(&ctl->irq_lock, LOCK_RANK_DEVICE, "irq_lock");
	waitq_init(&ctl->worker_wq, "ace worker");
	waitq_init(&ctl->quiesce_wq, "ace quiesce");
	waitq_init(&ctl->ready_wq, "ace ready");
	ACE_WAITQ_BIND(&ctl->worker_wq, &ctl->irq_lock);
	ACE_WAITQ_BIND(&ctl->quiesce_wq, &ctl->irq_lock);
	ACE_WAITQ_BIND(&ctl->ready_wq, &ctl->ctl_mutex);

	/* Gives the PCI core an owner before the first hardware acquisition. */
	error = drv_pci_device_set_driver_data(device, ctl);
	if (error != 0) {
		kern_free(ctl);

		return error;
	}

	/* Brings the controller up as far as the worker can take over. */
	stage = "start";
	error = ace_pci_start(ctl, &stage);
	if (error != 0) {
		kern_logf("ace: attach stopped at %s: %d\n", stage, error);

		/* Gives back whatever was acquired. */
		reason = "";
		(void)ace_pci_release(ctl, &reason);

		/*
		 * A controller that would not stop is kept so that a detach can
		 * try again, as the other drivers do.
		 */
		if (ctl->worker != NULL || ctl->irq_cookie != NULL) {
			kern_logf("ace: attach cleanup retained: %s\n", reason);

			return 0;
		}

		/* Removes the PCI core's pointer, then the controller. */
		(void)drv_pci_device_set_driver_data(device, NULL);
		ace_pci_fn_free(ctl);
		kern_free(ctl);

		return error;
	}

	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: attach done in %u ms\n",
		  (unsigned)kern_ticks_to_ms(clock_ticks() - started));

	/* Succeeded: the worker takes over from the link up. */
	return 0;
}

/*
 * Reads the controller's state for the log.
 */
static const char *
ace_pci_state_name(
	enum ace_ctl_state state)
{
	/* Names each state. */
	switch (state) {
	case ACE_STATE_UNBOUND:
		return "unbound";

	case ACE_STATE_RESET:
		return "reset";

	case ACE_STATE_CAPS:
		return "caps";

	case ACE_STATE_ACPI:
		return "acpi";

	case ACE_STATE_IRQ:
		return "irq";

	case ACE_STATE_WORKER:
		return "worker";

	case ACE_STATE_LINK_UP:
		return "link-up";

	case ACE_STATE_ENUMERATING:
		return "enumerating";

	case ACE_STATE_CODEC_IDENTIFIED:
		return "codec-identified";

	case ACE_STATE_SETUP_DONE1:
		return "setup-done";

	case ACE_STATE_FW_ROOT:
		return "fw-root";

	case ACE_STATE_CODEC_BOOTED:
		return "codec-booted";

	case ACE_STATE_STREAMS:
		return "streams";

	case ACE_STATE_PUBLISHED:
		return "published";

	case ACE_STATE_AMPS:
		return "amps";

	case ACE_STATE_READY:
		return "ready";

	case ACE_STATE_SETUP_FAILED:
		return "setup-failed";

	case ACE_STATE_REBUILDING:
		return "rebuilding";

	case ACE_STATE_RECOVERING:
		return "recovering";

	case ACE_STATE_RESTARTING:
		return "restarting";

	case ACE_STATE_BROKEN:
		return "broken";

	case ACE_STATE_SUSPENDED:
		return "suspended";

	case ACE_STATE_STOPPING:
		return "stopping";

	case ACE_STATE_STOPPED:
		return "stopped";

	case ACE_STATE_DETACH_FAILED:
		return "detach-failed";
	}

	/* A value outside the enumeration has no name. */
	return "unknown";
}

/*
 * Changes the state under ctl_mutex, for the steps of attach and the power
 * entry points.  The caller holds ctl_mutex.
 */
static void
ace_pci_state(
	struct ace_controller *ctl,
	enum ace_ctl_state state)
{
	ace_setup_set_state(ctl, state);
}

/*
 * Sets and clears markers under irq_lock.
 */
void
ace_pci_flags_update(
	struct ace_controller *ctl,
	unsigned set,
	unsigned clear)
{
	unsigned long irq_flags;

	/* Changes both sets of markers in one critical section. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->flags &= ~clear;
	ctl->flags |= set;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);
}

/*
 * Reads the markers under irq_lock.
 */
unsigned
ace_pci_flags(
	struct ace_controller *ctl)
{
	unsigned flags;
	unsigned long irq_flags;

	/* Reads the markers the interrupt handler and the worker share. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	flags = ctl->flags;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Reports the markers. */
	return flags;
}

/*
 * Enables the link interrupt again after the worker served it.
 */
void
ace_pci_link_interrupt_restore(
	struct ace_controller *ctl)
{
	unsigned flags;

	/* The enable bit stays down while suspend or detach winds the worker down. */
	flags = ace_pci_flags(ctl);
	if ((flags & (ACE_FLAG_SUSPENDING | ACE_FLAG_DETACHING)) != 0U)
		return;

	/* A stopped link has no interrupt to enable. */
	if ((flags & ACE_FLAG_LINK_ON) == 0U)
		return;

	/* Sets the enable bit without disturbing the power bits next to it. */
	ctl->io.update_shared32(ctl->io.context,
				ctl->sdw_link.link_offset + ACE_LINK_REG_LCTL,
				ACE_LCTL_INTEN,
				ACE_LCTL_INTEN);
}

/*
 * Reads the link control register's interrupt status for the polling path.
 */
int
ace_pci_link_interrupt_pending(
	struct ace_controller *ctl)
{
	uint32_t lctl;
	unsigned flags;

	/* A stopped link has no status to read. */
	flags = ace_pci_flags(ctl);
	if ((flags & ACE_FLAG_LINK_ON) == 0U)
		return 0;

	/* Reads the link's status; all ones means the device is gone. */
	lctl = ctl->io.read32(ctl->io.context, ctl->sdw_link.link_offset + ACE_LINK_REG_LCTL);
	if (lctl == 0xFFFFFFFFU)
		return 0;
	if ((lctl & ACE_LCTL_INTSTS) != 0U)
		return 1;

	/* The link has not raised an interrupt. */
	return 0;
}

/*
 * Brings the controller and the link up from reset.
 */
int
ace_pci_hw_up(
	struct ace_controller *ctl,
	const char **stage)
{
	int error;

	/*
	 * Marks the controller as out of reset before the reset starts, so a
	 * failure partway leaves the stop path holding it in reset.
	 */
	ace_pci_flags_update(ctl, ACE_FLAG_CTRL_UP, 0);

	/* Resets the controller, which also clears its pending status. */
	*stage = "controller-reset";
	error = ace_ctrl_reset(&ctl->io, ctl->pci);
	if (error != 0)
		return error;

	/* Enables the controller interrupt and clears the link-ownership bits. */
	error = ace_pci_controller_start(ctl, stage);
	if (error != 0)
		return error;

	/* Powers the link and starts the manager. */
	error = ace_pci_link_start(ctl, stage);
	if (error != 0)
		return error;

	/* Succeeded: the controller and the link are up. */
	return 0;
}

/*
 * Enables the controller interrupt and clears the link-ownership bits of
 * every link of the multiple-link capability.
 */
static int
ace_pci_controller_start(
	struct ace_controller *ctl,
	const char **stage)
{
	unsigned link;
	unsigned tag;
	int error;

	/* Turns on the controller and global interrupt enables. */
	*stage = "interrupt-enable";
	error = ace_ctrl_irq_enable(&ctl->io, 1);
	if (error != 0)
		return error;

	/* Takes every stream tag away from every link. */
	*stage = "link-ownership";
	for (link = 0;
	     link < ctl->ml_count;
	     link++) {
		for (tag = 1;
		     tag <= 15U;
		     tag++) {
			error = ace_ctrl_losidv_set(&ctl->io, ctl->ml_links[link].offset, tag, 0);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the controller reports its interrupts. */
	return 0;
}

/*
 * Powers the SoundWire link and starts the manager.
 *
 * The link interrupt marker is set before the link is powered: the interrupt
 * enable bit is the last step of the power-up, so a request of the manager
 * during the start is seen and counted rather than lost.
 */
static int
ace_pci_link_start(
	struct ace_controller *ctl,
	const char **stage)
{
	unsigned link;
	unsigned undo;
	int error;

	/* Marks the links on so the interrupt handler looks at them. */
	ace_pci_flags_update(ctl, ACE_FLAG_LINK_ON, 0);

	/* The links come up in the order of their numbers, each one powered and then started. */
	for (link = 0;
	     link < ACE_LINKS_MAX;
	     link++) {
		if ((ctl->link_mask & (1U << link)) == 0U)
			continue;

		/* Powers the link, synchronises it and enables its interrupt. */
		*stage = "link-power";
		error = ace_sdwshim_start(&ctl->io, &ctl->links[link].shim, &ctl->acpi.links[link].props);
		if (error != 0) {
			/*
			 * The start powered this link down again itself; the
			 * links that came up before it are stopped, last first.
			 */
			for (undo = link;
			     undo > 0U;
			     undo--) {
				if ((ctl->link_mask & (1U << (undo - 1U))) == 0U)
					continue;

				sdw_bus_stop(&ctl->links[undo - 1U].bus);
				(void)ace_sdwshim_stop(&ctl->io, &ctl->links[undo - 1U].shim,
						       &ctl->acpi.links[undo - 1U].props);
			}

			ace_pci_flags_update(ctl, 0, ACE_FLAG_LINK_ON);

			return error;
		}

		/* Starts the manager with the frame of the link. */
		*stage = "bus-start";
		error = sdw_bus_start(&ctl->links[link].bus, &ctl->shape);
		if (error != 0)
			return error;
	}

	/* Succeeded: the managers run and the peripherals can attach. */
	return 0;
}

/*
 * Stops the manager, powers the link down, masks the controller interrupt and
 * holds the controller in reset, doing only what the markers say is up.
 */
void
ace_pci_hw_down(
	struct ace_controller *ctl)
{
	unsigned flags;
	unsigned link;
	int error;

	flags = ace_pci_flags(ctl);

	/*
	 * Stops the managers first, then drops the marker before the links'
	 * power, so the interrupt handler never reads a link whose power is
	 * going away.  A link that was not started is stopped all the same: the
	 * power it never had is already gone.
	 */
	if ((flags & ACE_FLAG_LINK_ON) != 0U) {
		for (link = 0;
		     link < ACE_LINKS_MAX;
		     link++) {
			if ((ctl->link_mask & (1U << link)) == 0U)
				continue;

			sdw_bus_stop(&ctl->links[link].bus);
		}

		ace_pci_flags_update(ctl, 0, ACE_FLAG_LINK_ON);

		/* Powers the links down; a failure leaves it to the reset below. */
		for (link = 0;
		     link < ACE_LINKS_MAX;
		     link++) {
			if ((ctl->link_mask & (1U << link)) == 0U)
				continue;

			error = ace_sdwshim_stop(&ctl->io, &ctl->links[link].shim, &ctl->acpi.links[link].props);
			if (error != 0)
				kern_logf("ace: link power down failed: %d\n", error);
		}
	}

	/* Masks the interrupt and keeps the controller in reset. */
	if ((flags & ACE_FLAG_CTRL_UP) != 0U) {
		ace_pci_flags_update(ctl, 0, ACE_FLAG_CTRL_UP);
		(void)ace_ctrl_irq_enable(&ctl->io, 0);
		ace_pci_controller_hold(ctl);
	}
}

/*
 * Puts the controller into reset and waits for it to show.
 */
static void
ace_pci_controller_hold(
	struct ace_controller *ctl)
{
	uint32_t control;

	/* Clears the reset bit, leaving the controller's other bits as they are. */
	control = ctl->io.read32(ctl->io.context, ACE_REG_GCTL);
	ctl->io.write32(ctl->io.context, ACE_REG_GCTL, control & ~ACE_GCTL_CRST);

	/* Waits for the controller to enter reset; a stuck bit is not an error here. */
	(void)ace_io_poll32(&ctl->io, ACE_REG_GCTL, ACE_GCTL_CRST, 0, 100U, 100000U);
}

/*
 * Starts the worker thread.
 */
static int
ace_pci_worker_start(
	struct ace_controller *ctl)
{
	struct thread *worker;
	unsigned long irq_flags;
	int error;

	/* Creates the thread; it does not run until it is started. */
	error = kthread_create(ace_pci_worker, ctl, SCHED_PRIORITY_DEFAULT, &worker);
	if (error != 0)
		return error;

	/* Publishes the thread before it runs, so a stop finds it. */
	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->worker = worker;
	ctl->requests &= ~ACE_REQ_STOP;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Lets the thread run. */
	thread_start(worker);

	/* Succeeded: the worker runs. */
	return 0;
}

/*
 * Stops the worker thread and waits for it, at most timeout_ms.
 *
 * Returns EBUSY when the caller is the worker itself, when a stop is already
 * in progress, or when the worker does not end in time; the worker is then
 * still running and the caller may try again.
 */
static int
ace_pci_worker_stop(
	struct ace_controller *ctl,
	unsigned timeout_ms)
{
	struct thread *worker;
	uint64_t deadline;
	unsigned long irq_flags;
	int error;

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	/* A controller without a worker has nothing to stop. */
	worker = ctl->worker;
	if (worker == NULL) {
		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

		return 0;
	}

	/* The worker cannot join itself, and one joiner at a time is enough. */
	if (ctl->joining != 0U || worker == curthread) {
		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

		return EBUSY;
	}

	/*
	 * Asks the worker to stop and keeps its record alive while waiting;
	 * the marker tells a second stop that this one is in progress.
	 */
	ctl->requests |= ACE_REQ_STOP;
	ctl->joining = 1;
	thread_ref(worker);
	waitq_wake_all(&ctl->worker_wq);

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Waits until the worker has ended, or the time is up. */
	deadline = clock_ticks() + kern_ms_to_ticks(timeout_ms);
	error = kern_thread_wait_exit_until(worker, deadline);
	if (error != 0) {
		irq_flags = spin_lock_irqsave(&ctl->irq_lock);

		ctl->joining = 0;

		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

		thread_release(worker);

		/* The worker is still running. */
		return EBUSY;
	}

	/* Collects the ended thread. */
	error = thread_wait(worker, NULL);

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	ctl->joining = 0;
	if (error == 0)
		ctl->worker = NULL;

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

	/* Returns the reference taken for the wait. */
	thread_release(worker);

	/* Reports why the thread could not be collected. */
	if (error != 0)
		return error;

	/* Succeeded: the worker is gone. */
	return 0;
}

/*
 * Moves the state under ctl_mutex, for the steps of attach.
 */
static void
ace_pci_step(
	struct ace_controller *ctl,
	enum ace_ctl_state state)
{
	/* Takes the mutex the state is protected by. */
	mutex_lock(&ctl->ctl_mutex);

	ace_pci_state(ctl, state);

	mutex_unlock(&ctl->ctl_mutex);
}

/*
 * Brings the controller up as far as the worker can take over: the window,
 * the controller, the firmware's description, the interrupt, the worker, and
 * the link with the manager running.
 */
static int
ace_pci_start(
	struct ace_controller *ctl,
	const char **stage)
{
	struct sdw_bus_hooks hooks;
	uint32_t cdns_base;
	unsigned link;
	int error;

	/* Maps and claims the register window. */
	*stage = "map";
	error = ace_pci_map(ctl, stage);
	if (error != 0)
		return error;

	/* Resets the controller, which makes its capability list readable. */
	ace_pci_flags_update(ctl, ACE_FLAG_CTRL_UP, 0);

	*stage = "controller-reset";
	error = ace_ctrl_reset(&ctl->io, ctl->pci);
	if (error != 0)
		return error;

	ace_pci_step(ctl, ACE_STATE_RESET);

	/* Reads the capabilities, the links, the endpoint table and the firmware's properties. */
	*stage = "discover";
	error = ace_pci_discover(ctl, stage);
	if (error != 0)
		return error;

	ace_pci_step(ctl, ACE_STATE_ACPI);

	/* Makes the bus over the Cadence block of each link in use. */
	hooks.trouble = ace_pci_trouble;
	hooks.context = ctl;

	*stage = "bus-init";
	for (link = 0;
	     link < ACE_LINKS_MAX;
	     link++) {
		if ((ctl->link_mask & (1U << link)) == 0U)
			continue;

		cdns_base = ctl->links[link].shim.ext_pointer + ACE_SDW_CDNS_OFFSET +
		    ctl->links[link].shim.sublink * ACE_SDW_INSTANCE_STRIDE;
		error = sdw_bus_init(&ctl->links[link].bus, &ctl->links[link].cdns, &ctl->io, cdns_base, &hooks);
		if (error != 0)
			return error;

		/* The number the log lines name the link by. */
		ctl->links[link].bus.link = link;
		ctl->links[link].cdns.link = link;
	}

	/* Makes the stream pool and the fixed data port layout. */
	*stage = "streams";
	error = ace_pci_streams_init(ctl);
	if (error != 0)
		return error;

	/* Registers the interrupt. */
	*stage = "interrupt";
	error = ace_pci_irq_start(ctl, stage);
	if (error != 0)
		return error;

	ace_pci_step(ctl, ACE_STATE_IRQ);

	/* Starts the worker that serves the link. */
	*stage = "worker";
	error = ace_pci_worker_start(ctl);
	if (error != 0)
		return error;

	ace_pci_step(ctl, ACE_STATE_WORKER);

	/* Enables the controller's interrupt and powers the link. */
	error = ace_pci_controller_start(ctl, stage);
	if (error != 0)
		return error;

	error = ace_pci_link_start(ctl, stage);
	if (error != 0)
		return error;

	/*
	 * Hands the rest of the work to the worker, the state and the request in
	 * one hold of the mutex.  A worker that woke between them would see the
	 * link up with nothing asked, take it for an interrupted set-up, run it,
	 * and then run it once more for the request.
	 */
	mutex_lock(&ctl->ctl_mutex);

	ace_pci_state(ctl, ACE_STATE_LINK_UP);
	ace_setup_request(ctl, ACE_REQ_SETUP);

	mutex_unlock(&ctl->ctl_mutex);

	/* Succeeded: the link runs and the worker enumerates the codec. */
	return 0;
}

/*
 * Enables memory access, claims and maps the register window and the DMA
 * address range.
 */
static int
ace_pci_map(
	struct ace_controller *ctl,
	const char **stage)
{
	struct drv_pci_bar bar;
	int error;

	/* Remembers the enable bits so detach can put them back. */
	*stage = "enable-state";
	error = drv_pci_device_save_enable_state(ctl->pci, &ctl->enable_state);
	if (error != 0)
		return error;

	ctl->enable_saved = 1;

	*stage = "enable-memory";
	error = drv_pci_device_enable_memory(ctl->pci);
	if (error != 0)
		return error;

	/* The registers are in a memory window of the first BAR. */
	*stage = "bar0";
	error = drv_pci_device_bar(ctl->pci, 0, &bar);
	if (error != 0)
		return error;

	if (bar.type != DRV_PCI_BAR_MEMORY32 && bar.type != DRV_PCI_BAR_MEMORY64)
		return ENODEV;
	if (bar.size == 0U)
		return ENODEV;

	error = drv_pci_device_claim_bar(ctl->pci, 0);
	if (error != 0)
		return error;

	ctl->bar_claimed = 1;

	*stage = "map-bar0";
	error = drv_pci_device_map_bar(ctl->pci, 0,
				       DRV_PCI_MAP_READ | DRV_PCI_MAP_WRITE | DRV_PCI_MAP_NOCACHE,
				       &ctl->bar0);
	if (error != 0)
		return error;

	ctl->bar0_mapped = 1;

	/* Offsets are 32 bits wide, so a larger window counts as 4 GB. */
	ctl->bar_size = 0xFFFFFFFFU;
	if (ctl->bar0.size < (size_t)0xFFFFFFFFU)
		ctl->bar_size = (uint32_t)ctl->bar0.size;

	/* Fills the access port. */
	ctl->io.context = ctl;
	ctl->io.read8 = ace_pci_read8;
	ctl->io.write8 = ace_pci_write8;
	ctl->io.read16 = ace_pci_read16;
	ctl->io.write16 = ace_pci_write16;
	ctl->io.read32 = ace_pci_read32;
	ctl->io.write32 = ace_pci_write32;
	ctl->io.update_shared32 = ace_pci_update_shared32;
	ctl->io.spin_us = ace_pci_spin_us;
	ctl->io.sleep_us = ace_pci_sleep_us;
	ctl->io.now_us = ace_pci_now_us;

	/* The controller masters the bus to move audio. */
	*stage = "bus-master";
	error = drv_pci_device_set_bus_master(ctl->pci, true);
	if (error != 0)
		return error;

	ctl->bus_master = 1;

	*stage = "dma";
	error = drv_pci_device_set_dma_bits(ctl->pci, 64);
	if (error != 0)
		return error;

	ace_pci_log_identity(ctl);

	/* Succeeded: the registers can be reached. */
	return 0;
}

/*
 * Reads the capability list and the links, lists the endpoint table, reads
 * the firmware's properties and works out the codec's identity and the
 * frame the manager runs.
 */
static int
ace_pci_discover(
	struct ace_controller *ctl,
	const char **stage)
{
	struct drv_pci_address address;
	const struct ace_acpi_link *link;
	unsigned found;
	unsigned first;
	unsigned index;
	uint64_t window_end;
	uint32_t pci_adr;
	int error;

	/* Walks the capability list. */
	*stage = "caps";
	error = ace_caps_walk(ace_pci_read32, ctl, ctl->bar_size, &ctl->caps);
	if (error != 0)
		return error;

	ace_pci_log_caps(&ctl->caps);
	ace_pci_step(ctl, ACE_STATE_CAPS);

	/* The multiple-link capability carries the SoundWire link. */
	*stage = "ml";
	if (ctl->caps.ml == ACE_CAP_ABSENT)
		return ENODEV;

	error = ace_ml_enumerate(ace_pci_read32, ctl, ctl->bar_size, ctl->caps.ml,
				 ctl->ml_links, ACE_ML_LINKS_MAX, &ctl->ml_count);
	if (error != 0)
		return error;

	for (index = 0;
	     index < ctl->ml_count;
	     index++)
		kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: ml link %u id %u alt %u cap %#010x sublinks %u leptr %#x\n",
			  ctl->ml_links[index].index, ctl->ml_links[index].id,
			  ctl->ml_links[index].alt, (unsigned)ctl->ml_links[index].cap,
			  ctl->ml_links[index].sublinks, (unsigned)ctl->ml_links[index].leptr);

	error = ace_ml_find_soundwire(ctl->ml_links, ctl->ml_count, &found);
	if (error != 0)
		return error;

	/* The SoundWire registers must be inside the window. */
	*stage = "sdw-window";
	window_end = (uint64_t)ctl->ml_links[found].ptr + ACE_SDW_INSTANCE_STRIDE;
	if (window_end > (uint64_t)ctl->bar_size)
		return ENODEV;

	ctl->sdw_link.link_offset = ctl->ml_links[found].offset;
	ctl->sdw_link.ext_pointer = ctl->ml_links[found].ptr;
	ctl->sdw_link.sublink = 0;

	/* Lists the endpoint table in the log. */
	ace_pci_log_nhlt(ctl);

	/* Reads the properties the firmware gives the controller's function. */
	*stage = "acpi";
	drv_pci_device_address(ctl->pci, &address);
	pci_adr = ((uint32_t)address.device << 16) | (uint32_t)address.function;
	error = ace_acpi_read(pci_adr, &ctl->acpi);
	if (error != 0)
		return error;

	/* A machine whose links hold no peripheral the driver has a driver for is left alone. */
	error = ace_pci_links_select(ctl, ctl->ml_links[found].sublinks);
	if (error != 0)
		return error;

	/*
	 * The place of each link in use: the sublinks of the one SoundWire block
	 * follow each other, and the first link in use owns the synchronisation
	 * period the links share.
	 */
	for (first = 0;
	     (ctl->link_mask & ((unsigned)1U << first)) == 0U;
	     first++)
		;

	for (index = 0;
	     index < ACE_LINKS_MAX;
	     index++) {
		if ((ctl->link_mask & ((unsigned)1U << index)) == 0U)
			continue;

		ctl->links[index].shim.link_offset = ctl->sdw_link.link_offset;
		ctl->links[index].shim.ext_pointer = ctl->sdw_link.ext_pointer;
		ctl->links[index].shim.sublink = index;
		ctl->links[index].shim.sync_owner = (index == first) ? 1U : 0U;
	}

	/* The frame the manager runs, from the properties of the first link in use. */
	*stage = "shape";

	link = &ctl->acpi.links[first].props;
	if (link->rows == 0U || link->frame_rate == 0U)
		return ENODEV;

	ctl->shape.rows = link->rows;
	ctl->shape.columns = 8;
	ctl->shape.frame_rate_hz = link->frame_rate;
	ctl->shape.clock_hz = ctl->shape.rows * ctl->shape.columns * ctl->shape.frame_rate_hz;
	ctl->shape.mclk_hz = 19200000U;
	if (link->ip_clock_hz != 0U)
		ctl->shape.mclk_hz = link->ip_clock_hz / 2U;

	ace_pci_log_links(ctl);

	/* The drivers of the codec and the amplifiers are made once the layout is settled. */
	*stage = "fn";
	error = ace_pci_fn_create(ctl);
	if (error != 0)
		return error;

	/* Succeeded: the controller's layout is known. */
	return 0;
}

/*
 * Finds the table row of the codec a peripheral's address names.
 *
 * Returns the row, or NULL when the table does not know the manufacturer and
 * part; adr receives the decoded address either way.  A row whose operations
 * are NULL names a codec the driver knows but cannot drive.
 */
static const struct ace_fn_codec_entry *
ace_pci_codec_entry(
	uint64_t adr_value,
	struct sdw_adr *adr)
{
	/* A value that cannot be decoded names no codec. */
	if (sdw_adr_decode(adr_value, adr) != 0)
		return NULL;

	/* A manufacturer or part wider than the table's 16 bits cannot be in it. */
	if (adr->manufacturer > 0xFFFFU || adr->part > 0xFFFFU)
		return NULL;

	/* The table is searched by the manufacturer and the part. */
	return ace_fn_codec_find(ace_fn_codecs,
				 ace_fn_codec_count,
				 (uint16_t)adr->manufacturer,
				 (uint16_t)adr->part);
}

/*
 * Chooses the links the driver uses and sets link_mask.
 *
 * A link is used when the manager lists it, its quirk mask does not disable
 * it, it lies within the sublinks the controller has and its registers within
 * the controller's window, and it has a peripheral the driver has a driver
 * for.  A peripheral without a driver is left out and logged.  Returns 0 when
 * a link is used and ENODEV, after a log line saying why, when none is.
 * Nothing of the hardware has been started when this runs.
 */
static int
ace_pci_links_select(
	struct ace_controller *ctl,
	unsigned sublinks)
{
	const struct ace_acpi_link_info *info;
	const struct ace_fn_codec_entry *entry;
	struct sdw_adr adr;
	uint64_t window_end;
	unsigned drivers;
	unsigned link;
	unsigned index;

	ctl->link_mask = 0;
	for (link = 0;
	     link < ACE_ACPI_LINKS_MAX;
	     link++) {
		info = &ctl->acpi.links[link];

		/* The manager's list does not have the link. */
		if (info->listed == 0U)
			continue;

		/* The platform's quirk mask, when it gives one, can disable the link. */
		if ((info->props.present & ACE_ACPI_LINK_HAS_QUIRKS) != 0U &&
		    (info->props.quirk_mask & ACE_ACPI_LINK_QUIRK_BUS_DISABLE) != 0U)
			continue;

		/* Counts the peripherals the driver has a driver for. */
		drivers = 0;
		for (index = 0;
		     index < info->peripheral_count;
		     index++) {
			entry = ace_pci_codec_entry(info->peripheral[index].adr, &adr);
			if (entry != NULL && entry->ops != NULL)
				drivers++;
		}

		/* A link the controller has no sublink for cannot be used. */
		if (link >= sublinks) {
			if (drivers != 0U) {
				kern_logf("ace: link %u is beyond the %u sublinks of the controller, not used\n",
					  link, sublinks);
			}

			continue;
		}

		/* Reports the peripherals that are left out. */
		for (index = 0;
		     index < info->peripheral_count;
		     index++) {
			entry = ace_pci_codec_entry(info->peripheral[index].adr, &adr);
			if (entry != NULL && entry->ops != NULL)
				continue;

			kern_logf("ace: link %u: SoundWire peripheral %04x:%04x has no driver, ignored\n",
				  link, adr.manufacturer, adr.part);
		}

		/* A link with nothing to drive is not used. */
		if (drivers == 0U)
			continue;

		/* The registers of the link's sublink must lie within the window. */
		window_end = (uint64_t)ctl->sdw_link.ext_pointer + (uint64_t)ACE_SDW_INSTANCE_STRIDE * (link + 1U);
		if (window_end > (uint64_t)ctl->bar_size) {
			kern_logf("ace: link %u: the SoundWire registers lie beyond the controller's window, not used\n",
				  link);

			continue;
		}

		ctl->link_mask |= 1U << link;
	}

	/* No link left: nothing to drive. */
	if (ctl->link_mask == 0U) {
		kern_logf("ace: no SoundWire peripheral with a driver, not binding\n");
		return ENODEV;
	}

	/* Succeeded: the links in use are known. */
	return 0;
}

/*
 * Makes the drivers of the codecs the firmware lists on the links in use and
 * of the amplifiers under them.
 *
 * The peripherals are taken link by link, in the order of their addresses.
 * Each one the table has a driver for is made by ace_pci_fn_create_one.
 * Returns 0 when the drivers are made, an error when a codec's driver
 * refuses the firmware's properties.
 */
static int
ace_pci_fn_create(
	struct ace_controller *ctl)
{
	unsigned link;
	unsigned index;
	int error;

	for (link = 0;
	     link < ACE_ACPI_LINKS_MAX;
	     link++) {
		if ((ctl->link_mask & (1U << link)) == 0U)
			continue;

		for (index = 0;
		     index < ctl->acpi.links[link].peripheral_count;
		     index++) {
			error = ace_pci_fn_create_one(ctl, link, index);
			if (error != 0)
				return error;
		}
	}

	/* The selection of the links leaves at least one codec to make. */
	if (ctl->fn_count == 0U)
		return ENODEV;

	/* Succeeded: the codecs and their amplifiers have their drivers. */
	return 0;
}

/*
 * Makes the driver of one peripheral and of the amplifiers under it.
 *
 * The codec's operations are found by the peripheral's manufacturer and part
 * and the codec's data is created from the firmware's properties; it then
 * lists its amplifiers, and each one that has a driver is bound to the codec's
 * control bus.  The data lives in the controller until the driver allocates
 * it, so the controller serves one codec and two amplifiers; what exceeds that
 * is left out and logged.  A peripheral without a driver is left alone.
 */
static int
ace_pci_fn_create_one(
	struct ace_controller *ctl,
	unsigned link,
	unsigned index)
{
	const struct ace_acpi_link_info *info;
	const struct ace_acpi_peripheral *peripheral;
	const struct ace_fn_codec_entry *entry;
	const struct ace_codec_ops *ops;
	const struct ace_amp_ops *amp_ops;
	const struct ace_fn_amp_entry *amp_entry;
	const struct ace_ctrl_bus *bus;
	struct ace_fn_inst *fn;
	struct ace_fn_child child[ACE_FN_CHILDREN_MAX];
	struct ace_fn_env env;
	struct sdw_adr adr;
	unsigned count;
	unsigned slot;
	unsigned child_index;
	int error;

	info = &ctl->acpi.links[link];
	peripheral = &info->peripheral[index];

	/* The tables are searched by the codec's address; one the table has no driver for is left alone. */
	entry = ace_pci_codec_entry(peripheral->adr, &adr);
	if (entry == NULL || entry->ops == NULL)
		return 0;

	ops = entry->ops;

	/* A second codec has no storage until the driver allocates it. */
	if (ctl->fn_count >= ACE_FNS_EMBEDDED) {
		kern_logf("ace: link %u: peripheral %04x:%04x ignored, one codec only until the driver allocates\n",
			  link, adr.manufacturer, adr.part);

		return 0;
	}

	/* The storage the controller holds must be large enough for the driver's data. */
	if (ops->size > sizeof(ctl->codec_fn))
		return ENOMEM;

	/* What the codec's driver may look at while it is made. */
	kern_memset(&env, 0, sizeof(env));
	env.link = link;
	env.adr = peripheral->adr;
	env.props = info->prop + peripheral->prop_first;
	env.prop_count = peripheral->prop_count;
	env.ssid_vendor = drv_pci_device_subvendor(ctl->pci);
	env.ssid_device = drv_pci_device_subproduct(ctl->pci);

	/* Makes the codec's data and asks it for its amplifiers. */
	error = ops->create(&ctl->codec_fn, &env);
	if (error != 0)
		return error;

	count = 0;
	kern_memset(child, 0, sizeof(child));
	error = ops->children(&ctl->codec_fn, child, ACE_FN_CHILDREN_MAX, &count);
	if (error != 0)
		return error;

	fn = &ctl->fn[ctl->fn_count];
	fn->ops = ops;
	fn->priv = &ctl->codec_fn;
	fn->link = link;
	fn->acpi_index = index;
	fn->adr = adr;
	fn->dev_num = 0;
	fn->present = 0;
	fn->child_count = count;

	/* Binds each amplifier that has a driver to the control bus the codec lends. */
	bus = NULL;
	if (ops->child_bus != NULL)
		bus = ops->child_bus(fn->priv);

	for (child_index = 0;
	     child_index < count && bus != NULL;
	     child_index++) {
		slot = child[child_index].number;

		/* An amplifier beyond the storage the controller holds is left out. */
		if (slot >= ACE_AMPS_EMBEDDED) {
			kern_logf("ace: sidecar %u ignored, two amplifiers only until the driver allocates\n", slot);

			continue;
		}

		/* A type with no driver leaves its slot empty. */
		amp_entry = ace_fn_amp_find(ace_fn_amps, ace_fn_amp_count, entry->mfg, child[child_index].type);
		if (amp_entry == NULL || amp_entry->ops == NULL) {
			kern_logf("ace: sidecar %u type %#x has no driver, ignored\n",
				  slot, (unsigned)child[child_index].type);

			continue;
		}

		amp_ops = amp_entry->ops;
		if (amp_ops->size > sizeof(ctl->amp_fn[0]))
			continue;

		amp_ops->bind(&ctl->amp_fn[slot], bus, &child[child_index], &ctl->amp_mutex);

		ctl->amps[slot].ops = amp_ops;
		ctl->amps[slot].priv = &ctl->amp_fn[slot];
		ctl->amps[slot].parent = ctl->fn_count;
		if (ctl->amp_slots < slot + 1U)
			ctl->amp_slots = slot + 1U;
	}

	ctl->fn_count++;

	/* Succeeded: the codec and its amplifiers have their drivers. */
	return 0;
}

/*
 * Gives back the drivers of the codec and the amplifiers.
 *
 * The data is held by the controller until the driver allocates it, so there
 * is nothing to free; the tables are emptied so no stale pointer is left.
 */
static void
ace_pci_fn_free(
	struct ace_controller *ctl)
{
	unsigned index;

	/* Every slot is emptied, whether or not its driver was made. */
	for (index = 0;
	     index < ACE_AMPS_MAX;
	     index++) {
		ctl->amps[index].ops = NULL;
		ctl->amps[index].priv = NULL;
	}

	for (index = 0;
	     index < ACE_FNS_MAX;
	     index++) {
		ctl->fn[index].ops = NULL;
		ctl->fn[index].priv = NULL;
	}

	ctl->fn_count = 0;
	ctl->amp_slots = 0;
}

/*
 * Powers the codec down when there is one: it stops its clock and the jack
 * bias.
 */
static void
ace_pci_codec_power_off(
	struct ace_controller *ctl)
{
	/* A controller whose codec was never made has nothing to power down. */
	if (ctl->fn_count == 0U)
		return;

	ctl->fn[0].ops->power_off(ctl->fn[0].priv);
}

/*
 * Makes the pool of DMA streams from the controller's capabilities and the
 * mirror of the data ports from the fixed layout of the link.
 *
 * The playback port of the codec is the first of the two the layout offers.
 */
static int
ace_pci_streams_init(
	struct ace_controller *ctl)
{
	struct sdw_dp_layout play;
	struct sdw_dp_layout capture;
	uint16_t gcap;
	unsigned link;
	int error;

	/* The number of streams of each direction is in the global capabilities. */
	gcap = ctl->io.read16(ctl->io.context, ACE_REG_GCAP);
	error = ace_stream_pool_init(&ctl->pool, &ctl->io, gcap, drv_pci_device_dma(ctl->pci));
	if (error != 0)
		return error;

	/* The ports carry the fixed layout of the frame the manager runs. */
	error = sdw_alloc_fixed(&ctl->shape, ACE_PCI_PLAYBACK_PORT, &play, &capture);
	if (error != 0)
		return error;

	for (link = 0;
	     link < ACE_LINKS_MAX;
	     link++) {
		if ((ctl->link_mask & (1U << link)) == 0U)
			continue;

		error = sdw_port_init(&ctl->links[link].ports, &ctl->links[link].bus, &play, &capture);
		if (error != 0)
			return error;
	}

	/* Succeeded: the streams and the ports are ready to be used. */
	return 0;
}

/*
 * Gives back the DMA streams the set-up took and tells the interrupt handler
 * they are gone.
 */
static void
ace_pci_streams_put(
	struct ace_controller *ctl)
{
	unsigned direction;
	unsigned long irq_flags;

	for (direction = 0;
	     direction < ACE_DIRECTIONS;
	     direction++) {
		irq_flags = spin_lock_irqsave(&ctl->irq_lock);

		ctl->irq_index[direction] = ACE_STREAM_NONE;
		ctl->irq_running[direction] = 0;

		spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);

		/* A direction that took no stream has nothing to return. */
		if (ctl->dir[direction].hda == NULL)
			continue;

		ace_stream_put(&ctl->pool, ctl->dir[direction].hda);
		ctl->dir[direction].hda = NULL;
	}
}

/*
 * Allocates the interrupt and registers the handler.
 */
static int
ace_pci_irq_start(
	struct ace_controller *ctl,
	const char **stage)
{
	int error;

	/* One vector is enough: the handler serves every source. */
	*stage = "irq-allocate";
	error = drv_pci_device_allocate_irqs(ctl->pci,
					     DRV_PCI_IRQ_ALLOW_MSI | DRV_PCI_IRQ_ALLOW_INTX,
					     1, 1, &ctl->irq, &ctl->irq_count);
	if (error != 0)
		return error;

	/* Registers the handler under the driver's name. */
	*stage = "irq-establish";
	error = drv_pci_device_establish_irq(ctl->pci, &ctl->irq, ace_pci_interrupt,
					     ctl, "ace", &ctl->irq_cookie);
	if (error != 0) {
		drv_pci_device_free_irqs(ctl->pci, &ctl->irq, ctl->irq_count);
		ctl->irq_count = 0;
		ctl->irq_cookie = NULL;

		return error;
	}

	/* Succeeded: interrupts reach the handler once the controller enables them. */
	return 0;
}

/*
 * Logs the function's address, identity, class and the window.
 */
static void
ace_pci_log_identity(
	struct ace_controller *ctl)
{
	struct drv_pci_address address;
	struct drv_pci_bar bar;
	const char *bar4;
	int error;

	drv_pci_device_address(ctl->pci, &address);

	/* The fourth BAR belongs to the DSP, which this driver does not use. */
	bar4 = "no";
	error = drv_pci_device_bar(ctl->pci, 4, &bar);
	if (error == 0 && bar.type != DRV_PCI_BAR_NONE)
		bar4 = "yes";

	kern_logf("ace: %04x:%02x:%02x.%x %04x:%04x class %06x bar0 %#llx size %#llx bar4 %s%s\n",
		  (unsigned)address.segment, (unsigned)address.bus,
		  (unsigned)address.device, (unsigned)address.function,
		  (unsigned)drv_pci_device_vendor(ctl->pci),
		  (unsigned)drv_pci_device_product(ctl->pci),
		  (unsigned)drv_pci_device_class(ctl->pci),
		  (unsigned long long)ctl->bar0.physical_address,
		  (unsigned long long)ctl->bar0.size, bar4,
		  ctl->gen == ACE_GEN_3 ? " ace3" : "");
}

/*
 * Logs the offsets of the capabilities found, with a dash for an absent one.
 */
static void
ace_pci_log_caps(
	const struct ace_caps *caps)
{
	char pp[12];
	char ml[12];
	char spb[12];
	char drsm[12];
	char gts[12];

	/* Formats each offset the way the log shows it. */
	ace_pci_hex_text(pp, caps->pp);
	ace_pci_hex_text(ml, caps->ml);
	ace_pci_hex_text(spb, caps->spb);
	ace_pci_hex_text(drsm, caps->drsm);
	ace_pci_hex_text(gts, caps->gts);

	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: caps pp %s ml %s spb %s drsm %s gts %s\n", pp, ml, spb, drsm, gts);
}

/*
 * Lists the endpoints of the firmware's endpoint table in the log, and notes
 * in the controller whether the table has a digital microphone.
 */
static void
ace_pci_log_nhlt(
	struct ace_controller *ctl)
{
	struct ace_nhlt_endpoint endpoints[ACE_NHLT_LOG_MAX];
	const uint8_t *table;
	size_t length;
	unsigned count;
	unsigned shown;
	unsigned index;
	int error;

	/* The built-in microphone is the codec's until the table says otherwise. */
	ctl->pch_dmic = 0U;

	/* A machine without the table has nothing to list. */
	error = drv_acpi_table_lookup("NHLT", &table, &length);
	if (error != 0) {
		kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: nhlt table absent\n");

		return;
	}

	error = ace_nhlt_parse(table, length, endpoints, ACE_NHLT_LOG_MAX, &count);
	if (error != 0) {
		kern_logf("ace: nhlt parse failed: %d\n", error);

		return;
	}

	kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: nhlt %u endpoints\n", count);

	/* Only the endpoints the parse stored can be shown. */
	shown = count;
	if (shown > ACE_NHLT_LOG_MAX)
		shown = ACE_NHLT_LOG_MAX;

	for (index = 0;
	     index < shown;
	     index++)
		kern_logf_debug(KERN_LOG_CLASS_AUDIO, "ace: nhlt ep %u link %u dev %u dir %u vbus %u\n",
			  index, endpoints[index].link_type, endpoints[index].device_type,
			  endpoints[index].direction, endpoints[index].virtual_bus);

	/* A digital microphone on the PCH is out of the driver's reach. */
	if (ace_pci_nhlt_has_dmic(endpoints, shown) != 0U) {
		ctl->pch_dmic = 1U;
		kern_logf("ace: internal mic is a PCH DMIC; not supported without the DSP\n");
	}
}

/*
 * Tells whether the first count endpoints hold a digital-microphone capture
 * endpoint, one of the PDM link that records.
 */
static unsigned
ace_pci_nhlt_has_dmic(
	const struct ace_nhlt_endpoint *eps,
	unsigned count)
{
	unsigned index;

	/* One entry of the PDM link that captures is enough. */
	for (index = 0;
	     index < count;
	     index++) {
		if (eps[index].link_type == ACE_NHLT_LINK_PDM &&
		    eps[index].direction == ACE_NHLT_DIR_CAPTURE)
			return 1U;
	}

	/* No such endpoint. */
	return 0U;
}

/*
 * Logs the SoundWire links the driver leaves off, with the quirk each has.
 */
static void
ace_pci_log_links(
	const struct ace_controller *ctl)
{
	unsigned link;

	/* Links 1 to 3 that the manager lists and the driver does not use. */
	for (link = 1;
	     link <= 3U;
	     link++) {
		if ((ctl->acpi.manager_list & ((uint32_t)1U << link)) == 0U)
			continue;
		if ((ctl->link_mask & (1U << link)) != 0U)
			continue;

		kern_logf("sdw: link %u left off (quirk %#x)\n", link,
			  (unsigned)ctl->acpi.other_quirk[link - 1U]);
	}
}

/*
 * Writes a number as the log's %#x does, or a dash for an absent offset.
 * The text holds at most 11 characters and a terminator.
 */
static void
ace_pci_hex_text(
	char *text,
	uint32_t value)
{
	unsigned shift;
	unsigned digit;
	unsigned used;
	unsigned started;

	/* An absent capability is a dash. */
	if (value == ACE_CAP_ABSENT) {
		text[0] = '-';
		text[1] = '\0';

		return;
	}

	/* Zero has no prefix, as in %#x. */
	if (value == 0U) {
		text[0] = '0';
		text[1] = '\0';

		return;
	}

	text[0] = '0';
	text[1] = 'x';
	used = 2;
	started = 0;

	/* Writes the digits from the top, without leading zeros. */
	for (shift = 32;
	     shift > 0U;
	     shift -= 4U) {
		digit = (unsigned)((value >> (shift - 4U)) & 0xFU);
		if (digit == 0U && started == 0U)
			continue;

		started = 1;
		if (digit < 10U)
			text[used] = (char)('0' + digit);
		else
			text[used] = (char)('a' + (digit - 10U));
		used++;
	}

	text[used] = '\0';
}

/*
 * Gives back everything attach and the worker acquired, in reverse order.
 *
 * Returns EBUSY, with reason naming the resource, when the worker or the
 * interrupt would not go; nothing that they use has been returned then, and
 * a later call may try again.
 */
static int
ace_pci_release(
	struct ace_controller *ctl,
	const char **reason)
{
	unsigned flags;
	int error;

	/* The worker must be gone before anything it uses is returned. */
	error = ace_pci_worker_stop(ctl, ACE_WORKER_STOP_MS);
	if (error != 0) {
		*reason = "worker";

		return error;
	}

	/*
	 * Stops what the streams still run, stops the codec's clock and masks the
	 * controller's interrupt, so no source can raise the handler while it
	 * is removed.
	 */
	mutex_lock(&ctl->ctl_mutex);

	ace_audio_park(ctl, ACE_PARK_BROKEN);

	flags = ace_pci_flags(ctl);
	if ((flags & ACE_FLAG_LINK_ON) != 0U)
		ace_pci_codec_power_off(ctl);
	if ((flags & ACE_FLAG_CTRL_UP) != 0U)
		(void)ace_ctrl_irq_enable(&ctl->io, 0);

	mutex_unlock(&ctl->ctl_mutex);

	/* Removes the handler, which waits for a running one. */
	if (ctl->irq_cookie != NULL) {
		error = drv_pci_device_disestablish_irq_checked(ctl->pci, ctl->irq_cookie);
		if (error != 0) {
			*reason = "interrupt";

			return error;
		}

		ctl->irq_cookie = NULL;
	}

	if (ctl->irq_count != 0U) {
		drv_pci_device_free_irqs(ctl->pci, &ctl->irq, ctl->irq_count);
		ctl->irq_count = 0;
	}

	/* Powers the link down and holds the controller in reset. */
	mutex_lock(&ctl->ctl_mutex);

	ace_pci_hw_down(ctl);

	mutex_unlock(&ctl->ctl_mutex);

	/* The controller is in reset, so its DMA streams can be returned. */
	ace_pci_streams_put(ctl);

	/* Returns the bus mastering, the window and the enable bits. */
	if (ctl->bus_master != 0U) {
		(void)drv_pci_device_set_bus_master(ctl->pci, false);
		ctl->bus_master = 0;
	}

	if (ctl->bar0_mapped != 0U) {
		drv_pci_device_unmap_bar(ctl->pci, &ctl->bar0);
		ctl->bar0_mapped = 0;
	}

	if (ctl->bar_claimed != 0U) {
		drv_pci_device_release_bar(ctl->pci, 0);
		ctl->bar_claimed = 0;
	}

	if (ctl->enable_saved != 0U) {
		(void)drv_pci_device_restore_enable_state(ctl->pci, &ctl->enable_state);
		ctl->enable_saved = 0;
	}

	/* Succeeded: nothing of the controller is held. */
	return 0;
}

/*
 * Finds the address of a register in the mapped window, or NULL when the
 * access would leave it or is not aligned to its width.
 */
static volatile uint8_t *
ace_pci_address(
	struct ace_controller *ctl,
	uint32_t offset,
	unsigned width)
{
	uint64_t end;

	/* The access must be aligned and inside the window. */
	end = (uint64_t)offset + width;
	if ((offset % width) != 0U || end > (uint64_t)ctl->bar_size || ctl->bar0_mapped == 0U) {
		ctl->counters.io_range++;

		return NULL;
	}

	/* Succeeded: the address is inside the mapping. */
	return (volatile uint8_t *)ctl->bar0.address + offset;
}

/* Reads an 8-bit register; a bad offset reads as all ones. */
static uint8_t
ace_pci_read8(
	void *context,
	uint32_t offset)
{
	volatile uint8_t *address;
	uint8_t value;

	/* A bad offset reads as all ones. */
	address = ace_pci_address(context, offset, 1);
	if (address == NULL)
		return 0xFFU;

	/* Reads the register. */
	value = kern_mmio_read8(address);

	/* Succeeded: reports what the register holds. */
	return value;
}

/* Writes an 8-bit register; a bad offset is dropped. */
static void
ace_pci_write8(
	void *context,
	uint32_t offset,
	uint8_t value)
{
	volatile uint8_t *address;

	address = ace_pci_address(context, offset, 1);
	if (address == NULL)
		return;

	kern_mmio_write8(address, value);
}

/* Reads a 16-bit register; a bad offset reads as all ones. */
static uint16_t
ace_pci_read16(
	void *context,
	uint32_t offset)
{
	volatile uint8_t *address;
	uint16_t value;

	/* A bad offset reads as all ones. */
	address = ace_pci_address(context, offset, 2);
	if (address == NULL)
		return 0xFFFFU;

	/* Reads the register. */
	value = kern_mmio_read16(address);

	/* Succeeded: reports what the register holds. */
	return value;
}

/* Writes a 16-bit register; a bad offset is dropped. */
static void
ace_pci_write16(
	void *context,
	uint32_t offset,
	uint16_t value)
{
	volatile uint8_t *address;

	address = ace_pci_address(context, offset, 2);
	if (address == NULL)
		return;

	kern_mmio_write16(address, value);
}

/* Reads a 32-bit register; a bad offset reads as all ones. */
static uint32_t
ace_pci_read32(
	void *context,
	uint32_t offset)
{
	volatile uint8_t *address;
	uint32_t value;

	/* A bad offset reads as all ones. */
	address = ace_pci_address(context, offset, 4);
	if (address == NULL)
		return 0xFFFFFFFFU;

	/* Reads the register. */
	value = kern_mmio_read32(address);

	/* Succeeded: reports what the register holds. */
	return value;
}

/* Writes a 32-bit register; a bad offset is dropped. */
static void
ace_pci_write32(
	void *context,
	uint32_t offset,
	uint32_t value)
{
	volatile uint8_t *address;

	address = ace_pci_address(context, offset, 4);
	if (address == NULL)
		return;

	kern_mmio_write32(address, value);
}

/*
 * Replaces the masked bits of a register the interrupt handler also changes,
 * under the lock the handler takes.
 */
static void
ace_pci_update_shared32(
	void *context,
	uint32_t offset,
	uint32_t mask,
	uint32_t value)
{
	struct ace_controller *ctl;
	uint32_t current;
	unsigned long irq_flags;

	ctl = context;

	irq_flags = spin_lock_irqsave(&ctl->irq_lock);

	/* The read and the write must not be split by the handler. */
	current = ace_pci_read32(ctl, offset);
	current = (current & ~mask) | (value & mask);
	ace_pci_write32(ctl, offset, current);

	spin_unlock_irqrestore(&ctl->irq_lock, irq_flags);
}

/* Busy-waits for a short time off the monotonic counter. */
static void
ace_pci_spin_us(
	void *context,
	unsigned microseconds)
{
	uint64_t start;
	uint64_t now;
	uint64_t frequency;
	uint64_t ticks;
	int available;

	(void)context;

	/* A wait longer than the busy limit is the sleeping kind. */
	if (microseconds > ACE_IO_SPIN_MAX_US)
		microseconds = ACE_IO_SPIN_MAX_US;

	/* Without a counter the best is a short sleep. */
	available = kern_rtc_read_counter(&start, &frequency);
	if (!available || frequency == 0U) {
		kern_usleep_range(microseconds, microseconds);

		return;
	}

	ticks = ((uint64_t)microseconds * frequency + 999999U) / 1000000U;

	/* Reads the counter until the wanted number of ticks has passed. */
	do {
		available = kern_rtc_read_counter(&now, &frequency);
		if (!available)
			return;
	} while (now - start < ticks);
}

/* Sleeps for at least the time asked. */
static void
ace_pci_sleep_us(
	void *context,
	unsigned microseconds)
{
	(void)context;

	kern_usleep_range(microseconds, microseconds + microseconds / 4U + 50U);
}

/* Reads a monotonic time in microseconds. */
static uint64_t
ace_pci_now_us(
	void *context)
{
	uint64_t counter;
	uint64_t frequency;
	uint64_t ticks;
	uint64_t now;
	int available;

	(void)context;

	/* Falls back to the tick clock when the counter is unavailable. */
	available = kern_rtc_read_counter(&counter, &frequency);
	if (!available || frequency == 0U) {
		ticks = clock_ticks();
		now = (uint64_t)kern_ticks_to_ms(ticks) * 1000U;

		return now;
	}

	/* Splits the division so the product does not overflow. */
	now = (counter / frequency) * 1000000U + ((counter % frequency) * 1000000U) / frequency;

	/* Succeeded: reports the time. */
	return now;
}

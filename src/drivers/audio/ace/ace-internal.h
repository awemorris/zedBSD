/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The controller structure that the modules of the Intel ACE audio driver
 * share, with the lock order, the markers and the helper macros that go with
 * it.
 *
 * Lock order.  The locks are taken in this order and never against it:
 * ctl_mutex, amp_mutex, codec_mutex, spi_mutex, sdw_mutex, irq_lock.
 * ctl_mutex guards the controller state, the stream states and the
 * published node; amp_mutex guards the two amplifiers and is shared by them;
 * codec_mutex guards the codec; spi_mutex guards the codec's SPI master;
 * sdw_mutex guards the SoundWire manager, the peripheral states and the data
 * port mirror; irq_lock, a spinlock, guards the markers the interrupt
 * handler and the worker share and the read-modify-write of the shared
 * interrupt registers.  Interrupt context takes only irq_lock.
 *
 * Wait queues.  worker_wq and quiesce_wq sleep on irq_lock; ready_wq sleeps
 * on ctl_mutex through mutex_wait.  A queue is only woken with its condition
 * lock held, and a sleeper reads the queue's sequence before it looks at its
 * condition.
 *
 * The file may only be extended: later work adds fields and private
 * constants, and never removes or changes one that exists.
 */

#ifndef ACE_INTERNAL_H
#define ACE_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/generic/dma.h>
#include <drivers/kapi/atomic.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/waitq.h>
#include <drivers/pci/pci.h>
#include <uapi/audio.h>
#include <uapi/errno.h>

#include "ace-acpi.h"
#include "ace-audio.h"
#include "ace-caps.h"
#include "ace-ctrl.h"
#include "ace-dsd.h"
#include "ace-fn.h"
#include "ace-fw.h"
#include "ace-io.h"
#include "ace-nhlt.h"
#include "ace-sdwshim.h"
#include "ace-setup.h"
#include "ace-stream.h"
#include "cs35l56-cal.h"
#include "cs35l56-fn.h"
#include "cs35l56-wmfw.h"
#include "cs35l56.h"
#include "cs42l43-fn.h"
#include "cs42l43-seq.h"
#include "cs42l43-spi.h"
#include "cs42l43.h"
#include "sdw-alloc.h"
#include "sdw-bus.h"
#include "sdw-bus-set.h"
#include "sdw-cdns.h"
#include "sdw-cmd.h"
#include "sdw-port.h"

struct drv_audio_device;
struct drv_pci_device;
struct thread;

/*
 * The markers of ace_controller.flags, protected by irq_lock.
 *
 * SUSPENDING: from the start of suspend to the end of resume, the worker
 * does nothing but stop and quiesce.  DETACHING: detach has started, so no
 * node is published and the link interrupt is not re-enabled.  LINK_ON: the
 * link is powered and the manager runs; while it is clear no code touches
 * the manager, the codec, the amplifiers or the SPI master.  CTRL_UP: the
 * controller is out of reset; while it is clear no code touches the streams,
 * the controller interrupt or the link ownership bits.  LINK_ON implies
 * CTRL_UP.  QUIESCENT: the worker has stopped for suspend.  POLL_LCTL: the
 * worker reads the link control register on a timer because the link
 * interrupt does not reach the controller's status.
 */
#define ACE_FLAG_SUSPENDING	0x01U
#define ACE_FLAG_DETACHING	0x02U
#define ACE_FLAG_LINK_ON	0x04U
#define ACE_FLAG_CTRL_UP	0x08U
#define ACE_FLAG_QUIESCENT	0x10U
#define ACE_FLAG_POLL_LCTL	0x20U

/*
 * The request bits of ace_controller.requests, protected by irq_lock.
 *
 * The first four ask the worker to run a job.  EVENT means the link raised an
 * interrupt, AMP_CHECK asks for an amplifier health check, STOP asks the
 * worker to exit and STOP_JOB asks it to abandon the job in progress.
 */
#define ACE_REQ_SETUP		0x01U
#define ACE_REQ_REBUILD		0x02U
#define ACE_REQ_RESTART		0x04U
#define ACE_REQ_RECOVER		0x08U
#define ACE_REQ_EVENT		0x10U
#define ACE_REQ_AMP_CHECK	0x20U
#define ACE_REQ_STOP		0x40U
#define ACE_REQ_STOP_JOB	0x80U

/*
 * The number of directions a controller carries: playback is 0 and
 * recording is 1.
 */
#define ACE_DIRECTIONS 2U

/*
 * The generation of the audio controller, from the PCI id table's driver
 * data.  The first generation's SoundWire audio needs the DSP's firmware, so
 * the driver does not bind to it; the third is driven like the second.
 */
enum ace_gen {
	ACE_GEN_1 = 1,
	ACE_GEN_2 = 2,
	ACE_GEN_3 = 3
};

/*
 * The most functions, amplifiers and links the controller's tables hold, and
 * how many codecs and amplifiers the controller's own storage can serve until
 * the driver allocates them: one codec and two amplifiers.
 */
#define ACE_FNS_MAX		8U
#define ACE_AMPS_MAX		4U
#define ACE_FNS_EMBEDDED	1U
#define ACE_AMPS_EMBEDDED	2U

/*
 * The most links the controller drives: the sublinks of the SoundWire block
 * the platform's firmware can list.
 */
#define ACE_LINKS_MAX		4U

/*
 * One SoundWire link the controller drives: its place in the register window,
 * its manager, its bus and its data ports.
 *
 * The array of the controller has one entry per link number; an entry whose
 * bit in link_mask is clear is not used and is never initialised.  Everything
 * here is set at attach and the structures are guarded by their own locks.
 * The link number is the sublink number.
 */
struct ace_link {
	/* fields: begin */
	struct ace_sdw_link shim;
	struct sdw_cdns cdns;
	struct sdw_bus bus;
	struct sdw_ports ports;
	/* fields: end */
};

/*
 * One codec the controller drives: the operations that serve it, its data,
 * where it sits, the device number the bus gave it and whether it answered.
 *
 * ops and priv are set at attach and never changed; dev_num and present are
 * set by the worker and protected by ctl_mutex.  child_count is the number of
 * amplifiers the codec lists.
 */
struct ace_fn_inst {
	/* fields: begin */
	const struct ace_codec_ops *ops;
	void *priv;
	unsigned link;
	unsigned acpi_index;
	struct sdw_adr adr;
	unsigned dev_num;
	unsigned present;
	unsigned child_count;
	/* fields: end */
};

/*
 * One amplifier under a codec: the operations that serve it, its data and
 * the codec it sits under.  Set at attach and never changed.
 */
struct ace_amp_inst {
	/* fields: begin */
	const struct ace_amp_ops *ops;
	void *priv;
	unsigned parent;
	/* fields: end */
};

/*
 * The counters the log reports.
 *
 * gis, cis, sdw and stream_errors are increased by the interrupt handler
 * under irq_lock; the others by the worker alone.
 */
struct ace_counters {
	unsigned gis;
	unsigned cis;
	unsigned sdw;
	unsigned stream_errors[ACE_DIRECTIONS];
	unsigned stale;
	unsigned io_range;
};

/*
 * The state of one direction's stream.
 *
 * state is the stream's state; pll_held is nonzero when the stream holds a
 * clock reference, and is always 0 while the stream is idle or stalled;
 * hda is the DMA stream taken at set-up, or NULL; ring, fragment_bytes,
 * fragments and format are what prepare remembered and are kept from
 * prepare until the stream goes idle, so a stalled stream can be restarted.
 * Everything here is protected by ctl_mutex.
 */
struct ace_dir {
	enum ace_stream_state state;
	unsigned pll_held;
	struct ace_stream *hda;
	const struct drv_dma_buffer *ring;
	uint32_t fragment_bytes;
	uint32_t fragments;
	uint16_t format;
};

/*
 * The audio controller.
 *
 * One instance stands for one bound controller.  The attach code allocates
 * it and detach frees it.  Fields set at attach and never changed need no
 * lock; the others name their lock in the comment.
 */
struct ace_controller {
	/* Set at attach and never changed. */
	struct drv_pci_device *pci;
	struct drv_ace_io io;
	uint32_t bar_size;
	enum ace_gen gen;
	struct ace_acpi_config acpi;
	struct ace_caps caps;
	struct ace_sdw_link sdw_link;

	/* The locks, in the order in which they are taken. */
	struct mutex ctl_mutex;
	struct mutex amp_mutex;
	struct spinlock irq_lock;

	/*
	 * The wait queues.  worker_wq and quiesce_wq sleep on irq_lock;
	 * ready_wq sleeps on ctl_mutex.
	 */
	struct wait_queue worker_wq;
	struct wait_queue quiesce_wq;
	struct wait_queue ready_wq;

	/* The controller state, protected by ctl_mutex. */
	enum ace_ctl_state state;

	/* The markers (ACE_FLAG_*) and requests (ACE_REQ_*), under irq_lock. */
	unsigned flags;
	unsigned requests;

	/* The worker thread and its stop-in-progress mark, under irq_lock. */
	struct thread *worker;
	unsigned joining;

	/* What resume asks the worker to do, protected by ctl_mutex. */
	enum ace_resume_job resume_job;

	/*
	 * The job record.  The worker owns it while a job runs; resume may
	 * write it while the worker is quiescent.
	 */
	struct ace_setup_state setup;

	/* The framework's node and whether it exists, under ctl_mutex. */
	unsigned published;
	struct drv_audio_device *audio;

	/*
	 * The copy of audio the interrupt handler passes to the framework.
	 * It is set after publish succeeds and cleared before withdraw, under
	 * irq_lock.
	 */
	struct drv_audio_device *irq_audio;

	/* The streams, per direction. */
	struct ace_dir dir[ACE_DIRECTIONS];

	/*
	 * What the interrupt handler needs, under irq_lock: the stream
	 * index of each direction, whether its DMA runs, how many fragments
	 * have completed since prepare modulo the fragment count, and that
	 * count.
	 */
	unsigned irq_index[ACE_DIRECTIONS];
	unsigned irq_running[ACE_DIRECTIONS];
	unsigned irq_frag_done[ACE_DIRECTIONS];
	unsigned irq_fragments[ACE_DIRECTIONS];

	/*
	 * The route and the jack, the amplifier readiness and the volume of
	 * each direction, protected by ctl_mutex.  The volume is kept while
	 * the hardware cannot take it.
	 */
	enum ace_out route_out;
	enum ace_in route_in;
	enum ace_jack jack;
	unsigned amp_ready;

	/*
	 * Nonzero when the firmware's endpoint table lists a digital-microphone
	 * capture endpoint: the built-in microphone is then on the PCH, not on
	 * the codec's PDM input, and the driver records nothing from it.  Set at
	 * attach and not changed after.
	 */
	unsigned pch_dmic;
	struct audio_volume volume[ACE_DIRECTIONS];

	/*
	 * Nonzero when a volume was set while the hardware could not take it, so
	 * the worker writes it once the controller serves audio again.  Protected
	 * by ctl_mutex.
	 */
	unsigned volume_dirty[ACE_DIRECTIONS];

	/*
	 * The amplifiers, one bit each (bit 0 the left, bit 1 the right).
	 * amp_ready, above, says which of them can play: a bit is set when the
	 * amplifier's firmware runs and is cleared while it is set up again,
	 * when it fails and when the controller sleeps.  amp_held says which
	 * of them a protection event paused; they play again at the next
	 * start.  Both are protected by ctl_mutex.
	 */
	unsigned amp_held;

	/*
	 * Nonzero when the jack has to be read: set when something may have
	 * changed it, cleared when the worker tries to read it, whether or not
	 * the read works.  Protected by ctl_mutex.
	 */
	unsigned jack_pending;

	/*
	 * The clock tick at which the worker next looks for a protection event
	 * of the amplifiers that play.  Only the worker uses it.
	 */
	uint64_t amp_check_next;

	/*
	 * The clock tick at which the worker next moves the stalled streams on
	 * while the controller is broken.  Only the worker uses it.
	 */
	uint64_t broken_next;

	/* The modules' own structures, each guarded by its own lock. */
	struct sdw_cdns cdns;
	struct sdw_bus bus;
	struct sdw_ports ports;
	/*
	 * The next two records are no longer used: the codec and the
	 * amplifiers are the ones in codec_fn and amp_fn, which the drivers of
	 * the codec tables serve.
	 */
	struct cs42l43 codec;
	struct cs35l56 amp[2];
	struct ace_stream_pool pool;

	/* The counters of the log. */
	struct ace_counters counters;

	/*
	 * What attach acquired from the PCI core, kept to give back: the saved
	 * command bits, the claimed and mapped register window, the interrupt
	 * and its registration.  Set at attach and changed only by attach and
	 * detach.
	 */
	struct drv_pci_enable_state enable_state;
	unsigned enable_saved;
	unsigned bar_claimed;
	struct drv_pci_mapping bar0;
	unsigned bar0_mapped;
	struct drv_pci_irq irq;
	unsigned irq_count;
	void *irq_cookie;
	unsigned bus_master;

	/* The links of the multiple-link capability, found at attach. */
	struct ace_ml_link ml_links[ACE_ML_LINKS_MAX];
	unsigned ml_count;

	/*
	 * The identity the firmware describes for the codec, the device
	 * number the bus gave it and the frame the manager runs.  Set at
	 * attach, except codec_dev which the worker sets at enumeration.
	 */
	struct sdw_adr codec_adr;
	unsigned codec_dev;
	struct sdw_bus_shape shape;

	/*
	 * The functions and amplifiers the drivers of the codec tables serve.
	 * The data of the one codec and the two amplifiers is stored here until
	 * the driver allocates it; fn[] and amps[] point into it.  The
	 * vendor properties the drivers read are in acpi.  All are set at
	 * attach and never changed, except the fields of fn[] that name the
	 * worker as their writer.
	 */
	struct cs42l43_fn codec_fn;
	struct cs35l56_fn amp_fn[ACE_AMPS_EMBEDDED];
	struct ace_fn_inst fn[ACE_FNS_MAX];
	unsigned fn_count;
	struct ace_amp_inst amps[ACE_AMPS_MAX];
	unsigned amp_slots;

	/*
	 * The links the controller uses, one bit per link number: those of the
	 * manager's list that are not disabled, lie in the controller's
	 * window and have a peripheral with a driver.  Set at attach and
	 * never changed.
	 */
	unsigned link_mask;

	/*
	 * The links in use, indexed by link number.  They hold the manager, the
	 * bus and the data ports of each link; the single cdns, bus, ports and
	 * shape above are no longer used by the code, which reaches the bus of
	 * a codec through its link.
	 */
	struct ace_link links[ACE_LINKS_MAX];
};

/*
 * A test observation point that binds a wait queue to its condition lock.
 *
 * The test build defines it to check that a queue is only woken with its
 * lock held.  It is weak so that the kernel links without it and the call
 * is a null test the compiler removes.
 */
extern void ace_test_waitq_bind(struct wait_queue *queue, void *lock) __attribute__((weak));

/*
 * Tells the test build which lock is the condition lock of a wait queue.
 */
#define ACE_WAITQ_BIND(queue, lock)					\
	do {								\
		if (ace_test_waitq_bind != NULL)			\
			ace_test_waitq_bind((queue), (void *)(lock));	\
	} while (0)

/*
 * Returns EINVAL from the calling function when the named mutex is not held
 * by the calling thread.
 *
 * A function that must be called with a lock uses this on entry, so a caller
 * that forgets the lock is reported instead of silently racing.
 */
#define ACE_ASSERT_HELD(mutex_pointer)					\
	do {								\
		if (mutex_owned(mutex_pointer) == 0) {			\
			kern_logf("ace: assert: lock not held at %s:%d\n",	\
				  __FILE__, __LINE__);			\
			return EINVAL;					\
		}							\
	} while (0)

/*
 * The same as ACE_ASSERT_HELD for a function that returns nothing.
 */
#define ACE_ASSERT_HELD_VOID(mutex_pointer)				\
	do {								\
		if (mutex_owned(mutex_pointer) == 0) {			\
			kern_logf("ace: assert: lock not held at %s:%d\n",	\
				  __FILE__, __LINE__);			\
			return;						\
		}							\
	} while (0)

/* The value of a quirk mask the firmware did not give. */
#define ACE_ACPI_QUIRK_UNKNOWN 0xFFFFFFFFU

/*
 * The hardware steps the worker and the power entry points share.  They are
 * defined with the PCI entry.
 */

/*
 * Brings the controller and the link up from reset: the controller reset,
 * the controller interrupt, the link-ownership clear, the link power and the
 * manager start.
 *
 * Input: ctl is a controller whose registers are mapped; stage is not NULL.
 * Output: on success CTRL_UP and LINK_ON are set and the manager runs.  On
 * error *stage names the step that failed and the caller must call
 * ace_pci_hw_down.
 * Precondition: the worker is not running a job that uses the hardware; the
 * caller holds no spinlock.
 * Errors: those of the steps.
 * Locks: takes irq_lock inside; the caller may hold ctl_mutex.
 */
int
ace_pci_hw_up(
	struct ace_controller *ctl,
	const char **stage);

/*
 * Stops the manager, powers the link down, masks the controller interrupt and
 * holds the controller in reset, doing only what the markers say is up.
 *
 * Input: ctl is a controller.
 * Output: LINK_ON and CTRL_UP are clear.  A step that fails is skipped.
 * Precondition: the worker is not running a job that uses the hardware.
 * Errors: none.
 * Locks: takes irq_lock and sdw_mutex inside; the caller may hold ctl_mutex.
 */
void
ace_pci_hw_down(
	struct ace_controller *ctl);

/*
 * Sets and clears markers under irq_lock.
 *
 * Input: ctl is a controller; set and clear are ACE_FLAG_* masks.
 * Output: the markers are changed together.
 * Errors: none.
 * Locks: takes irq_lock; the caller must not hold it.
 */
void
ace_pci_flags_update(
	struct ace_controller *ctl,
	unsigned set,
	unsigned clear);

/*
 * Reads the markers under irq_lock.
 *
 * Input: ctl is a controller.
 * Output: returns the markers.
 * Errors: none.
 * Locks: takes irq_lock; the caller must not hold it.
 */
unsigned
ace_pci_flags(
	struct ace_controller *ctl);

/*
 * Enables the link interrupt again after the worker served it.
 *
 * Input: ctl is a controller.
 * Output: the enable bit of the link control register is set when the link
 * is on and neither suspend nor detach has started; nothing otherwise.
 * Errors: none.
 * Locks: takes irq_lock inside the shared update; the caller must not hold
 * it.
 */
void
ace_pci_link_interrupt_restore(
	struct ace_controller *ctl);

/*
 * Reads the link control register's interrupt status for the polling path.
 *
 * Input: ctl is a controller.
 * Output: returns nonzero when the link raises an interrupt and the link is
 * on, 0 otherwise.
 * Errors: none.
 * Locks: takes irq_lock to read the markers; the caller must not hold it.
 */
int
ace_pci_link_interrupt_pending(
	struct ace_controller *ctl);

#endif

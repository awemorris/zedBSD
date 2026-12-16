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
#include <uapi/audio.h>
#include <uapi/errno.h>

#include "ace-acpi.h"
#include "ace-audio.h"
#include "ace-caps.h"
#include "ace-ctrl.h"
#include "ace-dsd.h"
#include "ace-fw.h"
#include "ace-io.h"
#include "ace-nhlt.h"
#include "ace-sdwshim.h"
#include "ace-setup.h"
#include "ace-stream.h"
#include "cs35l56-cal.h"
#include "cs35l56-wmfw.h"
#include "cs35l56.h"
#include "cs42l43-seq.h"
#include "cs42l43-spi.h"
#include "cs42l43.h"
#include "sdw-alloc.h"
#include "sdw-bus.h"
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
	enum cs42l43_out route_out;
	enum cs42l43_in route_in;
	enum cs42l43_jack jack;
	unsigned amp_ready;
	struct audio_volume volume[ACE_DIRECTIONS];

	/* The modules' own structures, each guarded by its own lock. */
	struct sdw_cdns cdns;
	struct sdw_bus bus;
	struct sdw_ports ports;
	struct cs42l43 codec;
	struct cs35l56 amp[2];
	struct ace_stream_pool pool;

	/* The counters of the log. */
	struct ace_counters counters;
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

#endif

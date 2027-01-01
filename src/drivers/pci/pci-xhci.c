/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PCI xHCI host controller
 */

#include <drivers/pci/pci-xhci.h>
#include <drivers/pci/pci.h>
#include <drivers/pci/pci-xhci-capability.h>
#include <drivers/pci/pci-xhci-control.h>
#include <drivers/pci/pci-xhci-isoch.h>
#include <drivers/pci/pci-xhci-lifecycle.h>
#include <drivers/pci/pci-xhci-normal.h>
#include <drivers/pci/pci-xhci-queue.h>
#include <drivers/pci/pci-xhci-retry.h>
#include <drivers/pci/pci-xhci-suspend.h>
#include <drivers/usb/usb.h>
#include <drivers/kapi/kcrt.h>

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/io-stats.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/waitq.h>

#include <uapi/errno.h>
#include <limits.h>
#include "drivers/kapi/klog.h"
#include "drivers/kapi/kmem.h"
#include "drivers/kapi/device-io.h"
#include "drivers/kapi/irq.h"
#include "drivers/kapi/panic.h"
#include "drivers/kapi/sched-priority.h"

#define XHCI_USBCMD 0x00U

/*
 * The interrupter's moderation interval (IMODI), in units of 250 ns: the
 * controller raises its interrupt at most once in this time.  160 is 40 us,
 * as Linux sets it.  A mass storage command is three transfers (the CBW,
 * the data and the CSW), each waiting for its own interrupt before the next
 * is queued, so a long interval is paid three times a command: 4000 (1 ms)
 * made a 4 KiB read take about 3 ms on real controllers, whose stick
 * answers in well under a millisecond.  The earlier choice of 4000 had
 * compared only the HID callback rate, which 160 and 0 left the same, and
 * not the round trips of storage.  QEMU's xHCI does not model the
 * interval.  A build can choose another with -DKERN_XHCI_IMOD=N.
 */
#ifndef KERN_XHCI_IMOD
#define KERN_XHCI_IMOD 160U
#endif

#define XHCI_USBSTS 0x04U
#define XHCI_PAGESIZE 0x08U
#define XHCI_CRCR 0x18U
#define XHCI_DCBAAP 0x30U
#define XHCI_CONFIG 0x38U
#define XHCI_PORTSC(n) (0x400U + 0x10U * (n))
#define XHCI_CMD_RUN 0x01U
#define XHCI_CMD_RESET 0x02U
#define XHCI_CMD_INTE 0x04U
#define XHCI_STS_HALTED 0x01U
#define XHCI_STS_EINT 0x08U
#define XHCI_STS_FATAL 0x04U
#define XHCI_STS_CNR 0x00000800U
#define XHCI_PORT_CCS 0x00000001U
#define XHCI_PORT_PED 0x00000002U
#define XHCI_PORT_PR 0x00000010U
#define XHCI_PORT_PP 0x00000200U
#define XHCI_PORT_CSC 0x00020000U
#define XHCI_PORT_CHANGE 0x00fe0000U
#define XHCI_TRB_CYCLE 0x00000001U
#define XHCI_TRB_CHAIN 0x00000010U
#define XHCI_TRB_IOC 0x00000020U
#define XHCI_TRB_IDT 0x00000040U
#define XHCI_TRB_TYPE(n) ((uint32_t)(n) << 10)
#define XHCI_TRB_DIR_IN 0x00010000U
#define XHCI_TRB_SLOT(n) ((uint32_t)(n) << 24)
#define XHCI_RING_TRBS 256U
#define XHCI_RING_BYTES 4096U
#define XHCI_TRANSFER_RESERVE_SIZE DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE
#define XHCI_TIMEOUT 10000000U
/* Maximum command completion wait, independent of polling speed. */
#define XHCI_COMMAND_WAIT_SECONDS 5U
/* Bounded waits for a quiescence, a reset or an endpoint to run again. */
#define XHCI_WAIT_MS 1000U
/*
 * How soon the port worker scans the root ports again when a scan left work
 * no port change will announce: a device whose teardown a driver still holds,
 * or a change bit that was set after the scan read the port.
 */
#define XHCI_ROOT_RETRY_MS 100U
/* Scans in a row that may follow at once a scan that left change bits set. */
#define XHCI_ROOT_RESCANS 4U
/*
 * Isochronous endpoints: the Isoch TRB's type, Block Event
 * Interrupt, Interrupt-on-Short-Packet and Start Isoch ASAP bits; how long
 * a skip wait lasts before the worker stops the endpoint (more than two
 * URBs of 16 ms).
 */
#define XHCI_TRB_ISOCH 5U
#define XHCI_TRB_BEI 0x00000200U
#define XHCI_TRB_ISP 0x00000004U
#define XHCI_TRB_SIA 0x80000000U
#define XHCI_ISOCH_SKIP_MS 40U
/* TRSTRCY, the recovery interval after a port reset. */
#define XHCI_PORT_RECOVERY_MS 10U
#define XHCI_PCI_COMMAND 0x04U
/*
 * Save and Restore State (xHCI 1.2 section 4.23.2): the
 * command bits, the status bits, the device notification register, the
 * interrupter's registers, the port link states and the Stopped
 * completion codes.
 */
#define XHCI_DNCTRL 0x14U
#define XHCI_CMD_CSS 0x00000100U
#define XHCI_CMD_CRS 0x00000200U
#define XHCI_STS_SSS 0x00000100U
#define XHCI_STS_RSS 0x00000200U
#define XHCI_STS_SRE 0x00000400U
#define XHCI_STS_HCE 0x00001000U
#define XHCI_IMOD 0x24U
#define XHCI_ERSTSZ 0x28U
#define XHCI_ERSTBA 0x30U
#define XHCI_ERDP 0x38U
#define XHCI_PORT_PLS_SHIFT 5U
#define XHCI_PORT_PLS_MASK 0x000001e0U
#define XHCI_PORT_LWS 0x00010000U
#define XHCI_PORT_SPEED_SHIFT 10U
#define XHCI_PORT_SPEED_MASK 0x00003c00U
#define XHCI_PORT_PRESERVE 0x0e00c3e0U
#define XHCI_LINK_U0 0U
#define XHCI_LINK_U3 3U
#define XHCI_LINK_RESUME 15U
#define XHCI_SPEED_SUPER 4U
#define XHCI_COMPLETION_STOPPED 26U
#define XHCI_COMPLETION_STOPPED_LENGTH 27U
/* How long a port link may take to change, and the USB 2 resume signalling, in milliseconds. */
#define XHCI_LINK_WAIT_MS 20U
#define XHCI_RESUME_SIGNAL_MS 20U
/* How long the suspend waits for the transfers that send or control to finish. */
#define XHCI_SUSPEND_IDLE_MS 2000U

/* How many retries of a Transaction Error a controller logs. */
#define XHCI_RETRY_TELL_MAX 16U
/* The suspend's stages: running, gates closed with the controller running, and halted with its state saved. */
#define XHCI_SUSPEND_NONE 0U
#define XHCI_SUSPEND_GATED 1U
#define XHCI_SUSPEND_HALTED 2U
#define XHCI_PCI_BAR0 0x10U
#define XHCI_PCI_COMMAND_IO 0x0001U
#define XHCI_PCI_COMMAND_MEMORY 0x0002U
#define XHCI_PCI_COMMAND_MASTER 0x0004U
/* Stops this function from asserting a shared PCI pin after a fatal fault. */
#define XHCI_PCI_COMMAND_INTX_DISABLE 0x0400U
#define XHCI_PCI_COMMAND_ENABLE                                                \
	(XHCI_PCI_COMMAND_IO | XHCI_PCI_COMMAND_MEMORY |                       \
	 XHCI_PCI_COMMAND_MASTER)

struct xhci_trb {
	volatile uint32_t parameter_low, parameter_high, status, control;
};

struct xhci_erst {
	uint64_t address;
	uint32_t size, reserved;
};

struct xhci_ring {
	struct drv_dma_buffer dma;
	struct xhci_trb *trbs;
	unsigned enqueue, cycle;

	/*
	 * A TD put behind others on a running ring is handed over whole: with
	 * hold_first set, ring_push writes the next TRB with the cycle bit the
	 * controller reads as empty and notes it in held_index (held set), and
	 * ring_release_held gives that bit last, once every later TRB of the TD
	 * is in place.  Under active_lock, like the producer.
	 */
	unsigned hold_first, held, held_index;
};

struct xhci_endpoint {
	struct xhci_ring ring;
	/* Owned until checked endpoint drop or Disable Slot, including failed config. */
	struct drv_dma_buffer stream_contexts;
	struct xhci_ring streams[3];
	unsigned maximum_stream_id;

	/*
	 * The requests whose TDs are on the ring, in the order they were put
	 * there (pci-xhci-queue.h), and active, the head of that queue (NULL
	 * when it is empty).  An endpoint has one request at a time unless its
	 * class driver asked for more (drv_usb_endpoint_set_queue_depth, bulk
	 * only).  Under active_lock.
	 */
	struct drv_xhci_queue queue;
	struct xhci_request *active;
	unsigned dci;
	unsigned enabled, recovering;

	/*
	 * A completion that halted the endpoint is being handed to the USB
	 * core, which latches the halt before it publishes the end.  Until
	 * then the endpoint takes no transfer.  Under active_lock.
	 */
	unsigned halt_publishing;

	/*
	 * retry_pending: a Transaction Error halted the endpoint and its head
	 * TD waits for the worker to reset the endpoint with the transfer
	 * state preserved and run it again; the endpoint takes no new
	 * transfer meanwhile.  transaction_errors: how many times in a row
	 * the endpoint's TD was run again; a transfer that succeeded, a halt
	 * handed to the class driver, a reset and the enabling of the endpoint
	 * set it to 0.  Under active_lock.
	 */
	unsigned retry_pending, transaction_errors;

	/*
	 * An isochronous endpoint's bookkeeping (pci-xhci-isoch.h, NULL for
	 * any other) and when its skip wait ends (ticks), under active_lock.
	 */
	struct drv_xhci_isoch *isoch;
	uint64_t isoch_deadline;
};

struct xhci_device {
	struct drv_usb_device *usb;
	struct drv_dma_buffer output_context, input_context;
	struct xhci_endpoint endpoints[32];
	unsigned slot, context_entries;
	unsigned speed_id;

	/* Where the device is: its root port, the route below it, and its TT. */
	unsigned root_port;
	uint32_t route;
	unsigned tt_slot, tt_port, tt_multi;

	/* A hub: its downstream ports, TT think time and multiple TTs. */
	unsigned hub, hub_ports, hub_ttt, hub_mtt;
	unsigned quiescing, slot_disabled, default_owned;
	unsigned completions_busy;
	struct xhci_device *next;
};

struct xhci_urb_reservation;

struct xhci_request {
	struct drv_usb_urb *urb;
	struct xhci_device *device;
	struct drv_dma_buffer bounce;
	struct drv_dma_vector *vector;
	void *staging;
	unsigned normal_count;
	struct drv_dma_segment normal[DRV_DMA_VECTOR_MAX_SEGMENTS];
	struct xhci_endpoint *endpoint;
	struct xhci_ring *ring;
	unsigned stream_id;
	size_t length;
	unsigned first_trb;
	unsigned trb_count;
	unsigned slot;
	unsigned dci, port;
	int input;
	unsigned cancelling, transfer_seen, completion_code;
	unsigned short_seen;

	/*
	 * zero_packet: the request is a payload TD and then a TD of one
	 * zero-length TRB, its last.  payload_seen: the payload TD's event
	 * has come and the request waits for the zero-length TD's; the
	 * payload's code, residual and TRB are kept to end the request with.
	 * Under active_lock.
	 */
	unsigned zero_packet, payload_seen;
	unsigned payload_code, payload_trb_offset;
	size_t payload_residual;

	/*
	 * queued: the request is in its endpoint's queue.  aborted: it was
	 * retired without an event of its own, behind a head that halted the
	 * endpoint or with a cancel of its endpoint, so its completion is not
	 * logged as a transfer error.  Under active_lock.
	 */
	unsigned queued, aborted;

	/*
	 * halt_publication: the request's completion halted its endpoint and
	 * is published through drv_usb_hcd_complete_halted; the endpoint's
	 * halt_publishing stays up until that returns.  Under active_lock.
	 */
	unsigned halt_publication;
	unsigned reserved;
	struct xhci_urb_reservation *reservation;
	uint64_t reservation_generation;
	size_t short_actual;
	size_t completion_actual, completion_residual;
	unsigned completion_trb_offset;
	enum drv_usb_urb_status terminal_status;
	struct xhci_request *completion_next;
	/* The request's packets live in its endpoint's isochronous FIFO. */
	unsigned isoch;
};

struct xhci_urb_reservation {
	struct xhci_request request;
	struct drv_dma_buffer backing;
	struct drv_dma_vector *vector;
	size_t capacity;
	uint64_t generation;
	unsigned busy;
};

struct xhci_controller {
	struct drv_pci_device *pci;
	struct drv_pci_mapping mapping;
	struct drv_pci_bar original_bar;
	struct drv_pci_enable_state pci_enable_state;
	volatile uint8_t *capability, *operational, *runtime, *doorbells;
	struct drv_dma_buffer dcbaa, command_memory, event_memory, erst_memory;
	struct drv_dma_buffer scratchpad_array, *scratchpads;
	struct xhci_ring command;
	struct xhci_trb *events;
	unsigned event_dequeue, event_cycle, context_size, max_slots, ports;
	unsigned version;	/* HCIVERSION, BCD */
	unsigned scratchpad_count;
	struct drv_usb_hcd hcd;
	struct drv_usb_bus *bus;
	struct drv_pci_irq irq;
	void *irq_cookie;
	struct xhci_device *devices;
	struct xhci_request *completion_head, *completion_tail;

	/* Events naming a queued TD behind its head, which are ignored; the first few are logged.  Under active_lock. */
	unsigned queue_events_ignored;
	struct xhci_request transfer_request;
	struct drv_dma_buffer transfer_reserve;
	struct spinlock active_lock;
	struct xhci_trb command_event;
	uint64_t command_address;
	struct thread *port_worker;
	volatile unsigned command_busy, command_failed, completion_busy;
	volatile unsigned irq_busy;
	/* IRQ publishes fatal status; no command can retire DMA after a fault. */
	uint32_t irq_fault_status;
	volatile unsigned event_busy;
	/*
	 * Whether interrupts were enabled when the holder of event_busy took
	 * it; written and read only by that holder, which gets them back as
	 * they were when it gives event_busy up.
	 */
	bool event_irq_enabled;
	volatile unsigned command_event_ready;
	/*
	 * The interrupter enable (IMAN.IE) the driver wants: on once the
	 * controller runs and off after quiesce.  Every IMAN write is made
	 * from this flag under event_lock, never by reading IMAN back, so the
	 * IRQ handler's acknowledgement cannot enable a quiesced interrupter.
	 * It is never masked while a command polls.
	 */
	unsigned interrupter_enabled;

	/*
	 * Protected by active_lock.  active_count counts the requests queued on
	 * every endpoint; these counts provide bounded controller teardown
	 * barriers.
	 */
	unsigned active_count;
	unsigned endpoint_recoveries_busy;
	unsigned transfer_reserve_busy;
	unsigned operations_busy;
	unsigned submissions_busy;
	unsigned completion_dispatch_busy;
	unsigned controller_stopping;
	/*
	 * The port worker sleeps on port_waitq until a port change or a stop
	 * is published under port_lock (which the interrupt takes too).
	 */
	volatile unsigned port_pending, port_stopping, root_ready;
	struct spinlock port_lock;
	struct wait_queue port_waitq;
	unsigned bar_claimed, bar_mapped, original_bar_valid, pci_state_saved;
	volatile unsigned default_slot;
	unsigned dma_quiesced, hcd_registered, irq_allocated, quarantined;
	unsigned legacy_offset, legacy_claimed;
	uint32_t legacy_control;
	unsigned is_dwc3;
	struct xhci_controller *next;

	/*
	 * S0 idle.  suspend_state, read and written under
	 * active_lock (and read by the interrupt), moves from
	 * XHCI_SUSPEND_NONE to GATED at the start of xhci_suspend(): from then
	 * on operations wait, a submission puts its TRBs on the ring without
	 * ringing the doorbell (except, while the suspend waits for the
	 * controller to go idle, a transfer the suspend waits for), and a
	 * Stopped transfer event leaves its request on the ring.  HALTED means the controller is halted with its
	 * internal state saved and the interrupt ignores the controller.
	 * The registers below are what the Restore State needs written back,
	 * suspended_ports marks the root ports the suspend put in U3, and
	 * suspend_worker says the port worker ran and is to be started again.
	 */
	volatile unsigned suspend_state;
	unsigned suspend_worker;
	unsigned suspend_reinit;
	uint32_t saved_dnctrl, saved_config, saved_imod, saved_erstsz;
	uint64_t saved_dcbaap, saved_erstba;
	uint8_t suspended_ports[32];

	/*
	 * The speed class of each suspended root port (one for SuperSpeed),
	 * the progress of each port's return from U3, and the root ports that
	 * did not come back.  The device on a port that did not come back is
	 * not rung and is taken away through forced_port_change.  They belong
	 * to the suspend and resume, which run one at a time; the lost ports
	 * are also read under active_lock by the doorbell ring.
	 */
	uint8_t suspended_super[32];
	uint8_t resume_lost_ports[32];
	struct drv_xhci_port_resume port_resume[256];

	/*
	 * The root ports whose connection a reset after the sleep reports as
	 * changed, so that the USB core takes the devices it
	 * knew away and enumerates the ports again.  Cleared by the hub's
	 * ClearPortFeature(C_PORT_CONNECTION).  Under active_lock for writes
	 * by the resume; the root hub requests read and clear it on the port
	 * worker's thread.
	 */
	uint8_t forced_port_change[32];

	/*
	 * The USB 3 root ports the port worker gave a warm reset because
	 * their link would not train (Inactive, Compliance or cold attach),
	 * so that the same trouble does not get one again and again.  Cleared
	 * when the port comes back and by the hub's
	 * ClearPortFeature(C_PORT_CONNECTION).  Under active_lock.
	 */
	uint8_t warm_marked_ports[32];

	/*
	 * How many warm resets each root port was given lately, and which ports
	 * were given up.  Cleared by a real connection change.  Under
	 * active_lock.
	 */
	struct drv_xhci_warm_window warm_windows[256];

	/*
	 * Isochronous endpoints: finished
	 * requests waiting for their callbacks (delivered even while a command
	 * holds the ring, since an isochronous callback only wakes a thread),
	 * whether a dispatch runs, and the worker that stops endpoints after a
	 * skip wait and recovers halted ones: its thread, whether it has work
	 * or is to stop, and whether it is working (the suspend and the
	 * quiesce wait for it).  Under active_lock except the atomics.  The
	 * worker sleeps on isoch_waitq, its condition lock isoch_lock (which
	 * the interrupt takes too), until work or the stop is published, or
	 * until the earliest skip wait ends.
	 */
	struct xhci_request *isoch_head, *isoch_tail;
	unsigned isoch_dispatch_busy;

	/*
	 * The worker also runs the bulk and interrupt endpoints' retries of a
	 * Transaction Error (xhci_retry_work).  no_soft_retry: the controller
	 * is one whose retry is not relied on.  suspend_retry_open: set from
	 * the moment the suspend closes the gates until the hold of
	 * active_lock in which its wait decided idle or time up; in between the
	 * retries run, so the TDs they run again can finish, and so do the
	 * submissions of the transfers the suspend waits for (their doorbell
	 * rings).  retries_told: how many retries were logged.  Under
	 * active_lock.
	 */
	unsigned no_soft_retry, suspend_retry_open, retries_told;
	struct thread *isoch_worker;
	volatile unsigned isoch_pending, isoch_stopping, isoch_working;
	volatile unsigned isoch_worker_made;
	struct spinlock isoch_lock;
	struct wait_queue isoch_waitq;
};

static struct xhci_controller *controllers;

static int xhci_urb_reserve(struct drv_usb_hcd *hcd, struct drv_usb_urb *urb, size_t capacity, void **result);
static void xhci_urb_unreserve(struct drv_usb_hcd *hcd, void *opaque);
static void *xhci_urb_reserve_buffer(struct drv_usb_hcd *hcd, void *opaque, size_t *capacity);
static int xhci_sg_plan(struct xhci_request *request, size_t length);
static int xhci_sg_short(const struct xhci_request *request, unsigned offset, size_t residual, size_t *actual);
static int xhci_isoch_open(struct xhci_controller *c, struct drv_xhci_isoch **isoch);
static int xhci_isoch_slot(const struct xhci_endpoint *ep, uint64_t pointer, unsigned *slot);
static enum drv_usb_iso_status xhci_isoch_status(unsigned result);
static void xhci_isoch_take_locked(struct xhci_controller *c, struct xhci_device *d, struct xhci_endpoint *ep, enum drv_usb_urb_status terminal, struct drv_usb_urb *keep, struct xhci_request **kept);
static int xhci_isoch_event_locked(struct xhci_controller *c, const struct xhci_trb *event);
static void xhci_isoch_finish(struct xhci_controller *c, struct xhci_request *r);
static void xhci_isoch_drain(struct xhci_controller *c);
static void xhci_isoch_kick(struct xhci_controller *c);
static void xhci_isoch_wake(struct xhci_controller *c, int stop);
static void xhci_isoch_wait(struct xhci_controller *c, uint64_t deadline);
static int xhci_isoch_address(const struct xhci_request *r, size_t offset, size_t length, uint64_t *address);
static int xhci_isoch_enqueue(struct xhci_controller *c, struct drv_usb_hcd *h, struct xhci_device *d, struct xhci_endpoint *ep, unsigned dci, struct drv_usb_urb *u);
static int xhci_isoch_quiet(struct xhci_controller *c, struct xhci_device *d, struct xhci_endpoint *ep, unsigned dci, int empty);
static int xhci_isoch_dequeue_slot(struct xhci_controller *c, struct xhci_device *d, struct xhci_endpoint *ep, unsigned dci, unsigned *slot);
static int xhci_isoch_queued_locked(const struct xhci_endpoint *ep, const struct drv_usb_urb *u);
static int xhci_isoch_cancel(struct xhci_controller *c, struct xhci_device *d, struct xhci_endpoint *ep, unsigned dci, struct drv_usb_urb *keep, enum drv_usb_urb_status terminal);
static uint64_t xhci_isoch_work(struct xhci_controller *c);
static void xhci_isoch_worker(void *argument);
static int xhci_isoch_worker_start(struct xhci_controller *c);
static void xhci_isoch_worker_stop(struct xhci_controller *c);
static int xhci_isoch_busy_locked(const struct xhci_endpoint *ep);
static void xhci_isoch_drain_controller(struct xhci_controller *c);
static bool xhci_transfer_busy_isoch_locked(struct xhci_controller *c);
static void xhci_sg_enqueue(struct xhci_ring *ring, const struct xhci_request *request, int input, size_t packet_size, int zero_packet);
static void xhci_request_release(struct xhci_controller *, struct xhci_request *);
static uint8_t rd8(volatile uint8_t *b, unsigned o);
static uint32_t rd32(volatile uint8_t *b, unsigned o);
static void xhci_ring_doorbell(struct xhci_controller *controller, unsigned slot, uint32_t target);
static void xhci_command_timeout_report(struct xhci_controller *controller);
static void wr32(volatile uint8_t *b, unsigned o, uint32_t v);
static void wr8(volatile uint8_t *b, unsigned o, uint8_t v);
static void wr64(volatile uint8_t *b, unsigned o, uint64_t v);
static struct xhci_controller *hcd_controller(struct drv_usb_hcd *h);
static int wait_bits(volatile uint8_t *b, unsigned o, uint32_t mask, uint32_t wanted);
static void xhci_bar_raw(struct drv_pci_device *device, enum drv_pci_bar_type type, uint32_t *low, uint32_t *high);
static void xhci_pci_identity(struct drv_pci_device *device);
static int xhci_restore_bar(struct xhci_controller *controller);
static int xhci_bus_master_disable(struct xhci_controller *controller);
static int xhci_pci_quiesce(struct xhci_controller *controller);
static void xhci_legacy_release(struct xhci_controller *controller);
static int xhci_pci_release(struct xhci_controller *controller);
static void xhci_mark_quarantined(struct xhci_controller *controller);
static void xhci_quarantine(struct xhci_controller *controller, const char *stage, int error);
static struct xhci_ring *xhci_stream_ring(struct xhci_endpoint *, unsigned);
static void xhci_streams_free(struct xhci_controller *, struct xhci_endpoint *);
static int xhci_streams_configure(struct drv_usb_hcd *, struct drv_usb_endpoint *, unsigned, unsigned *);
static int xhci_endpoint_dequeue_all(struct xhci_controller *, struct xhci_device *, struct xhci_endpoint *, unsigned, unsigned *);

static int ring_alloc(struct xhci_controller *c, struct xhci_ring *r);
static void ring_free(struct xhci_controller *c, struct xhci_ring *r);
static uint64_t ring_push(struct xhci_ring *r, uint64_t parameter, uint32_t status, uint32_t control);
static void ring_release_held(struct xhci_ring *r);
static void xhci_event_dequeue_publish_locked(struct xhci_controller *c, unsigned clear_busy);
static void xhci_irq_fail(struct xhci_controller *c, uint32_t status);
static int event_take(struct xhci_controller *c, struct xhci_trb *out);
static void event_lock(struct xhci_controller *c);
static void event_unlock(struct xhci_controller *c);
static int transfer_claim(struct xhci_controller *c, const struct xhci_trb *event);
static void xhci_interrupter_write_locked(struct xhci_controller *c, unsigned acknowledge);
static void xhci_completion_drain(struct xhci_controller *c);
static unsigned xhci_endpoint_state(struct xhci_controller *c, struct xhci_device *d, unsigned dci);
static void port_change_defer(struct xhci_controller *c);
static uint64_t xhci_event_pointer(const struct xhci_trb *event);
static int command_ex(struct xhci_controller *c, uint64_t parameter, uint32_t status, uint32_t control, unsigned *slot, unsigned *completion);
static int command(struct xhci_controller *c, uint64_t parameter, uint32_t status, uint32_t control, unsigned *slot);
static int ownership(struct xhci_controller *c);
static void fill_slot(struct xhci_controller *c, struct xhci_device *d, void *context, unsigned entries);
static void fill_endpoint(struct xhci_controller *c, void *context, struct xhci_endpoint *ep, const struct drv_xhci_endpoint_context_words *encoded);
static struct xhci_device *xhci_usb_device(struct drv_usb_device *u);
static struct xhci_device *xhci_slot_device_locked(struct xhci_controller *c, unsigned slot);
static struct xhci_request * xhci_event_request_locked(struct xhci_controller *c, const struct xhci_trb *event, unsigned *trb_offset, unsigned *position);
static int xhci_request_publish_locked(struct xhci_controller *c, struct xhci_request *request, unsigned depth);
static void xhci_queue_abort_locked(struct xhci_controller *c, struct xhci_endpoint *endpoint, enum drv_usb_urb_status terminal);
static void xhci_request_finish_locked(struct xhci_controller *c, struct xhci_request *request, unsigned code, size_t residual, unsigned trb_offset);
static int xhci_submit_refusal_error(enum drv_xhci_submit_refusal refusal);
static enum drv_xhci_error_action xhci_transfer_error_locked(struct xhci_controller *c, struct xhci_request *request, unsigned code, unsigned *retries);
static uint64_t xhci_retry_work(struct xhci_controller *c);
static int xhci_endpoint_worker_ensure(struct xhci_controller *c);
static void xhci_queue_mark_cancelling_locked(struct xhci_endpoint *endpoint, unsigned cancelling);
static unsigned xhci_queue_depth(const struct xhci_endpoint *endpoint, struct drv_usb_urb *urb);
static int xhci_request_unlink_locked(struct xhci_controller *c, struct xhci_request *request);
static void xhci_recovery_leave_locked(struct xhci_controller *c, struct xhci_endpoint *endpoint);
static int xhci_device_recovery_busy_locked(const struct xhci_device *device);
static int xhci_device_request_busy_locked(const struct xhci_device *device);
static void xhci_default_owner_release(struct xhci_controller *c, struct xhci_device *d);
static void xhci_device_release(struct drv_usb_hcd *h, struct xhci_device *d);
static int xhci_device_enable(struct drv_usb_hcd *h, struct drv_usb_device *u);
static int xhci_device_place(struct xhci_controller *c, struct xhci_device *d);
static int xhci_hub_configure(struct drv_usb_hcd *h, struct drv_usb_device *u, unsigned ports, unsigned multi_tt, unsigned think_time);
static int xhci_set_address(struct drv_usb_hcd *h, struct drv_usb_device *u, unsigned address);
static void xhci_device_disable(struct drv_usb_hcd *h, struct drv_usb_device *u);
static int xhci_endpoint_enable(struct drv_usb_hcd *h, struct drv_usb_endpoint *usbep);
static int xhci_endpoint_disable(struct drv_usb_hcd *h, struct drv_usb_endpoint *usbep);
static void xhci_completion_finish(struct xhci_controller *c, struct xhci_request *request);
static int xhci_irq(void *argument);
static void xhci_port_worker(void *argument);
static void xhci_port_warm_recover(struct xhci_controller *c);
static int xhci_port_changes_left(struct xhci_controller *c);
static void xhci_port_wait(struct xhci_controller *c, uint64_t deadline);
static void xhci_port_wake(struct xhci_controller *c, int stop);
static int xhci_worker_start(struct xhci_controller *c);
static void xhci_worker_stop(struct xhci_controller *c);
static unsigned normal_trb_count(uint64_t address, size_t length);
static uint64_t enqueue_normal(struct xhci_ring *ring, uint64_t address, size_t length, int input, size_t maximum_packet_size, int zero_packet);
static int xhci_endpoint_restart_empty(struct xhci_controller *c, struct xhci_device *d, struct xhci_endpoint *endpoint, unsigned dci, unsigned stream);
static int xhci_endpoint_recover(struct xhci_controller *c, struct xhci_device *d, struct xhci_endpoint *endpoint, unsigned dci);
static int xhci_endpoint_reset(struct drv_usb_hcd *h, struct drv_usb_endpoint *usbep);
static struct xhci_request *xhci_request_alloc(struct xhci_controller *c, struct drv_usb_hcd *h, size_t length, unsigned flags, struct drv_usb_urb *urb, int *error);
static int xhci_submission_enter(struct xhci_controller *c);
static int xhci_operation_enter(struct xhci_controller *c);
static void xhci_operation_leave(struct xhci_controller *c);
static void xhci_submission_leave(struct xhci_controller *c);
static int xhci_urb_enqueue(struct drv_usb_hcd *h, struct drv_usb_urb *u);
static int xhci_cancel_request(struct xhci_controller *c, struct xhci_device *d, struct xhci_request *r, enum drv_usb_urb_status others);
static void xhci_cancel_diagnose(struct xhci_controller *c, const struct xhci_request *r);
static int xhci_urb_dequeue(struct drv_usb_hcd *h, struct drv_usb_urb *u);
static int xhci_endpoint_quiesce(struct xhci_controller *c, struct xhci_device *d, unsigned dci);
static int xhci_suspend(struct drv_pci_device *device);
static int xhci_resume(struct drv_pci_device *device);
static int xhci_suspend_gate(struct xhci_controller *c);
static int xhci_suspend_wait_idle(struct xhci_controller *c);
static bool xhci_transfer_busy_locked(struct xhci_controller *c, unsigned *slot, unsigned *dci);
static int xhci_suspend_stop_endpoints(struct xhci_controller *c);
static void xhci_suspend_ports(struct xhci_controller *c);
static int xhci_suspend_halt(struct xhci_controller *c);
static int xhci_resume_restore(struct xhci_controller *c);
static int xhci_resume_run(struct xhci_controller *c);
static void xhci_resume_ports(struct xhci_controller *c);
static void xhci_resume_endpoints_locked(struct xhci_controller *c);
static void xhci_suspend_end(struct xhci_controller *c, bool ring);
static void xhci_resume_fail(struct xhci_controller *c, const char *stage, int error);
static int xhci_resume_reinit(struct xhci_controller *c);
static int xhci_reinit_forget_devices(struct xhci_controller *c);
static int xhci_reinit_reset(struct xhci_controller *c);
static int xhci_reinit_start(struct xhci_controller *c);
static int xhci_port_forced(const struct xhci_controller *c, unsigned port);
static void xhci_port_link_set(struct xhci_controller *c, unsigned port, unsigned link);
static int xhci_port_link_wait(struct xhci_controller *c, unsigned port, unsigned link, unsigned milliseconds);
static void xhci_resume_port_apply(struct xhci_controller *c, unsigned port, enum drv_xhci_port_resume_step step, uint8_t *lost, unsigned *recovery);
static void xhci_resume_port_log(struct xhci_controller *c, unsigned port, uint64_t elapsed_ms, uint32_t portsc, int lost);
static void xhci_sleep_ms(unsigned milliseconds);
static int xhci_dwc3_init_host(struct xhci_controller *c);
static int xhci_device_quiesce(struct drv_usb_hcd *h, struct drv_usb_device *u);
static uint32_t xhci_frame(struct drv_usb_hcd *h);
static int xhci_root_status(struct drv_usb_hcd *h, void *b, size_t n, size_t *a);
static int xhci_root_control(struct drv_usb_hcd *h, const struct drv_usb_control_request *r, void *b, size_t n, size_t *a);
static int xhci_root_port_reset(struct drv_usb_hcd *h, unsigned port);
static void xhci_scratchpads_free(struct xhci_controller *c);
static int xhci_scratchpads_alloc(struct xhci_controller *c);
static void xhci_controller_drain_requests(struct xhci_controller *c);
static int xhci_submission_quiesce(struct xhci_controller *c);
static int xhci_irq_quiesce(struct xhci_controller *c);
static int xhci_irq_disestablish(struct xhci_controller *c);
static int xhci_quiesce(struct drv_usb_hcd *h);
static int xhci_release_resources(struct drv_usb_hcd *h);
static void xhci_stop(struct drv_usb_hcd *h);
static int xhci_stop_checked(struct drv_usb_hcd *h);
static int xhci_start(struct drv_usb_hcd *h);
static int xhci_guarded_device_enable(struct drv_usb_hcd *h, struct drv_usb_device *u);
static int xhci_guarded_set_address(struct drv_usb_hcd *h, struct drv_usb_device *u, unsigned address);
static int xhci_guarded_device_quiesce(struct drv_usb_hcd *h, struct drv_usb_device *u);
static void xhci_guarded_device_disable(struct drv_usb_hcd *h, struct drv_usb_device *u);
static int xhci_guarded_urb_dequeue(struct drv_usb_hcd *h, struct drv_usb_urb *u);
static int xhci_guarded_endpoint_enable(struct drv_usb_hcd *h, struct drv_usb_endpoint *endpoint);
static int xhci_guarded_endpoint_reset(struct drv_usb_hcd *h, struct drv_usb_endpoint *endpoint);
static int xhci_guarded_endpoint_disable(struct drv_usb_hcd *h, struct drv_usb_endpoint *endpoint);
static uint32_t xhci_guarded_frame(struct drv_usb_hcd *h);
static int xhci_device_bus_address(struct drv_usb_hcd *h, struct drv_usb_device *u, unsigned *address);
static int xhci_guarded_root_status(struct drv_usb_hcd *h, void *buffer, size_t length, size_t *actual);
static int xhci_guarded_root_control(struct drv_usb_hcd *h, const struct drv_usb_control_request *request, void *buffer, size_t length, size_t *actual);
static int xhci_guarded_root_port_reset(struct drv_usb_hcd *h, unsigned port);
static int xhci_root_port_relink(struct drv_usb_hcd *h, unsigned port);
static int xhci_attach(struct drv_pci_device *d, const struct drv_pci_id *id);
static int xhci_detach(struct drv_pci_device *d, unsigned flags);

_Static_assert(KERN_XHCI_IMOD <= 65535U, "xHCI IMOD interval range");

/* Device operation and registration tables. */
static const struct drv_usb_hcd_ops xhci_ops = {
	.start = xhci_start,
	.quiesce = xhci_quiesce,
	.stop = xhci_stop,
	.device_enable = xhci_guarded_device_enable,
	.device_set_address = xhci_guarded_set_address,
	.device_quiesce = xhci_guarded_device_quiesce,
	.device_disable = xhci_guarded_device_disable,
	.urb_enqueue = xhci_urb_enqueue,
	.urb_reserve = xhci_urb_reserve,
	.urb_unreserve = xhci_urb_unreserve,
	.urb_reserve_buffer = xhci_urb_reserve_buffer,
	.urb_dequeue = xhci_guarded_urb_dequeue,
	.endpoint_enable = xhci_guarded_endpoint_enable,
	.endpoint_streams = xhci_streams_configure,
	.endpoint_disable = xhci_guarded_endpoint_disable,
	.endpoint_reset = xhci_guarded_endpoint_reset,
	.frame_number = xhci_guarded_frame,
	.root_hub_status = xhci_guarded_root_status,
	.root_hub_control = xhci_guarded_root_control,
	.root_port_reset = xhci_guarded_root_port_reset,
	.root_port_relink = xhci_root_port_relink,
	.hub_configure = xhci_hub_configure,
	.device_bus_address = xhci_device_bus_address};

#define PCI_VENDOR_INTEL 0x8086U
#define PCI_DEVICE_INTEL_MRFLD_USB  0x119eU
#define PCI_DEVICE_INTEL_MRFLD_USB2 0x119dU
#define PCI_DEVICE_INTEL_BYT_USB    0x0f37U
#define PCI_DEVICE_INTEL_BSW_USB    0x22b7U

/*
 * Synopsys DesignWare USB3 (DWC3) Global Registers
 * Offset from BAR0: 0xc100 - 0xc5ff
 */
#define DWC3_GCTL 0xc110U
#define DWC3_GCTL_PRTCAPDIR(n) (((uint32_t)(n) & 3U) << 12)
#define DWC3_GCTL_PRTCAP_HOST 1U
#define DWC3_GCTL_PRTCAP_DEVICE 2U
#define DWC3_GCTL_PRTCAP_OTG 3U
#define DWC3_GCTL_CORESOFTRESET (1U << 11)
#define DWC3_GEVTEN 0xc114U

#define DWC3_GSNPSID 0xc120U
#define DWC3_GSNPSID_MASK 0xffff0000U
#define DWC3_SYNOPSYS_ID 0x55330000U

#define DWC3_GUSB2PHYCFG0 0xc200U
#define DWC3_GUSB2PHYCFG_SUSPHY (1U << 6)

#define DWC3_GUSB3PIPECTL0 0xc2c0U
#define DWC3_GUSB3PIPECTL_SUSPHY (1U << 17)

/* DWC3 Global Event Buffer Registers */
#define DWC3_GEVNTSIZ0 0xc408U
#define DWC3_GEVNTSIZ_INTMASK (1U << 31)
#define DWC3_GEVNTCNT0 0xc40cU

/* DWC3 Device Registers */
#define DWC3_DCTL 0xc704U
#define DWC3_DCTL_RUN_STOP (1U << 31)
#define DWC3_DEVTEN 0xc70cU
#define DWC3_DALEPENA 0xc720U

/* DWC3 OTG Registers */
#define DWC3_OCFG 0xcc00U
#define DWC3_OEVT 0xcc08U
#define DWC3_OEVTEN 0xcc0cU

static const struct drv_pci_id ids[] = {
	{
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		0x0c0330U, 0xffffffU, 0
	},
	{
		PCI_VENDOR_INTEL, PCI_DEVICE_INTEL_MRFLD_USB,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		0U, 0U, 0
	},
	{
		PCI_VENDOR_INTEL, PCI_DEVICE_INTEL_MRFLD_USB2,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		0U, 0U, 0
	},
	{
		PCI_VENDOR_INTEL, PCI_DEVICE_INTEL_BYT_USB,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		0U, 0U, 0
	},
	{
		PCI_VENDOR_INTEL, PCI_DEVICE_INTEL_BSW_USB,
		DRV_PCI_ANY_ID, DRV_PCI_ANY_ID,
		0U, 0U, 0
	}
};

static struct drv_pci_driver driver = {
	.name = "xhci",
	.ids = ids,
	.id_count = sizeof(ids) / sizeof(ids[0]),
	.attach = xhci_attach,
	.detach = xhci_detach,
	.suspend = xhci_suspend,
	.resume = xhci_resume
};

/*
 * Registers this driver with the PCI bus.
 */
int
drv_pci_xhci_driver_register(
	void)
{
	int error;

	/* Obtains the drv pci driver register result. */
	error = drv_pci_driver_register(&driver);

	/* Returns the computed result. */
	return error;
}

/*
 * Probes the root ports of every controller this driver holds.
 */
void
drv_pci_xhci_probe_roots(
	void)
{
	struct xhci_controller *c;

	/* Process each linked entry. */
	for (c = controllers; c; c = c->next) {
		/* Classifies the current input character. */
		if (c->quarantined)
			continue;
		/* Initial enumeration has the same worker ownership as hotplug.
		 * The boot idle task must not retain the global topology gate. */
		__atomic_store_n(&c->root_ready, 1U, __ATOMIC_RELEASE);
		port_change_defer(c);
	}
}

/* Reads one byte of a controller register. */
static uint8_t
rd8(
	volatile uint8_t *b,
	unsigned o)
{
	/* Returns the computed result. */
	return b[o];
}
/* Reads one 32-bit controller register. */
static uint32_t
rd32(
	volatile uint8_t *b,
	unsigned o)
{
	uint32_t register_value;

	/* Orders later DMA reads after the device register has been observed. */
	register_value = *(volatile uint32_t *)(b + o);
	kern_io_read_barrier();

	/* Succeeded: the caller sees the ordered device register. */
	return register_value;
}
/* Writes one 32-bit controller register. */
static void
wr32(
	volatile uint8_t *b,
	unsigned o,
	uint32_t v)
{
	*(volatile uint32_t *)(b + o) = v;

	kern_io_barrier();
}
/* Writes one byte of a controller register. */
static void
wr8(
	volatile uint8_t *b,
	unsigned o,
	uint8_t v)
{
	b[o] = v;
	kern_io_barrier();
}
/* Writes one 64-bit controller register, low half first. */
static void
wr64(
	volatile uint8_t *b,
	unsigned o,
	uint64_t v)
{
	wr32(b, o, (uint32_t)v);
	wr32(b, o + 4U, (uint32_t)(v >> 32));
}

/* Completes a posted PCI doorbell before the caller waits for DMA events. */
static void
xhci_ring_doorbell(
	struct xhci_controller *controller,
	unsigned slot,
	uint32_t target)
{
	unsigned offset;

	/* Delivers ring publication across the bridge, then flushes the posted write. */
	offset = slot * 4U;
	wr32(controller->doorbells, offset, target);
	(void)rd32(controller->doorbells, offset);
}

/* Captures the command and event engine state after command admission has failed. */
static void
xhci_command_timeout_report(
	struct xhci_controller *controller)
{
	uint32_t usb_status;
	uint32_t command_control;
	uint32_t command_high;
	uint32_t interrupt_management;
	uint32_t event_control;
	unsigned event_index;
	unsigned event_cycle;
	uint16_t pci_command;
	int error;
	bool enabled;

	/* Samples the PCI and xHCI engines without acknowledging or resetting them. */
	pci_command = 0;
	error = drv_pci_device_config_read16(controller->pci,
					     XHCI_PCI_COMMAND,
					     &pci_command);
	if (error != 0) {
		kern_logf("xhci: timeout PCI command read failed (%d)\n",
			  error);
	}

	/* Reads controller status even when PCI configuration is unavailable. */
	usb_status = rd32(controller->operational, XHCI_USBSTS);
	command_control = rd32(controller->operational, XHCI_CRCR);
	command_high = rd32(controller->operational, XHCI_CRCR + 4U);
	interrupt_management = rd32(controller->runtime, 0x20U);

	/* Keeps the event cursor and expected cycle consistent with IRQ consumption. */
	enabled = kern_irq_disable();
	event_lock(controller);

	event_index = controller->event_dequeue;
	event_cycle = controller->event_cycle;
	event_control = controller->events[event_index].control;

	event_unlock(controller);

	/* Restores delivery after the protected cursor snapshot. */
	if (enabled)
		kern_irq_enable();

	/* Distinguishes stopped/faulted DMA from an event-ring or PCI command failure. */
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: timeout USBSTS=%08x CRCR=%08x:%08x IMAN=%08x PCI=%04x "
			"read=%d\n",
			usb_status,
			command_high,
			command_control,
			interrupt_management,
			(unsigned)pci_command,
			error);
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: timeout command=%llx event=%llx ERST=%llx dequeue=%u "
			"cycle=%u control=%08x\n",
			(unsigned long long)controller->command.dma.device_address,
			(unsigned long long)controller->event_memory.device_address,
			(unsigned long long)controller->erst_memory.device_address,
			event_index,
			event_cycle,
			event_control);
}
/* Takes the controller behind a host controller handle. */
static struct xhci_controller *
hcd_controller(
	struct drv_usb_hcd *h)
{
	/* Returns the computed result. */
	return (void *)h->private_data[0];
}

/* Spins until selected register bits read the wanted value. */
static int
wait_bits(
	volatile uint8_t *b,
	unsigned o,
	uint32_t mask,
	uint32_t wanted)
{
	unsigned n;
	uint32_t value;

	/* Process each element required by the operation. */
	for (n = 0; n < XHCI_TIMEOUT; n++) {
		/* Checks the drv xhci mmio32 valid result. */
		value = rd32(b, o);
		if (!drv_xhci_mmio32_valid(value))
			return EIO;

		/* Validates the current value. */
		if ((value & mask) == wanted)
			return 0;
	}

	/* Failed. */
	return ETIMEDOUT;
}

/* Reads the two halves of a base address register. */
static void
xhci_bar_raw(
	struct drv_pci_device *device,
	enum drv_pci_bar_type type,
	uint32_t *low,
	uint32_t *high)
{
	*low = 0xffffffffU;
	*high = 0;
	(void)drv_pci_device_config_read32(device, XHCI_PCI_BAR0, low);

	/* Handles the type condition. */
	if (type == DRV_PCI_BAR_MEMORY64) {
		*high = 0xffffffffU;
		(void)drv_pci_device_config_read32(device, XHCI_PCI_BAR0 + 4U,
						   high);
	}
}

/* Records what the PCI configuration space says this device is. */
static void
xhci_pci_identity(
	struct drv_pci_device *device)
{
	struct drv_pci_address address, bridge_address;
	struct drv_pci_bus *bus;
	struct drv_pci_device *bridge;

	drv_pci_device_address(device, &address);
	bus = drv_pci_device_bus(device);

	/* Handles the bridge availability. */
	bridge = bus != NULL ? drv_pci_bus_bridge(bus) : NULL;
	if (bridge != NULL) {
		drv_pci_device_address(bridge, &bridge_address);
		kern_logf_debug(KERN_LOG_CLASS_USB,
				"xhci: pci %04x:%02x:%02x.%u id=%04x:%04x "
				"sub=%04x:%04x rev=%02x parent=%04x:%02x:%02x.%u\n",
				address.segment, address.bus, address.device,
				address.function, drv_pci_device_vendor(device),
				drv_pci_device_product(device),
				drv_pci_device_subvendor(device),
				drv_pci_device_subproduct(device),
				drv_pci_device_revision(device),
				bridge_address.segment, bridge_address.bus,
				bridge_address.device, bridge_address.function);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_USB,
				"xhci: pci %04x:%02x:%02x.%u id=%04x:%04x "
				"sub=%04x:%04x rev=%02x parent=root\n",
				address.segment, address.bus, address.device,
				address.function, drv_pci_device_vendor(device),
				drv_pci_device_product(device),
				drv_pci_device_subvendor(device),
				drv_pci_device_subproduct(device),
				drv_pci_device_revision(device));
	}
}

/* Puts the base address register back the way it was found. */
static int
xhci_restore_bar(
	struct xhci_controller *controller)
{
	int function_result;
	struct drv_pci_bar current;
	int error;

	/* Handles the controller condition. */
	if (!controller->original_bar_valid)
		return 0;

	/* Checks the operation status. */
	error = drv_pci_device_bar(controller->pci, 0, &current);
	if (error != 0)
		return error;

	/* Handles the current condition. */
	if (current.bus_address == controller->original_bar.bus_address)
		return 0;

	/* Obtains the drv pci device assign bar result. */
	function_result = drv_pci_device_assign_bar(
		controller->pci, 0, controller->original_bar.bus_address);

	/* Returns the computed result. */
	return function_result;
}

/* Stops the controller from mastering the bus. */
static int
xhci_bus_master_disable(
	struct xhci_controller *controller)
{
	uint16_t command;
	int error;

	/* Checks the operation status. */
	error = drv_pci_device_set_bus_master(controller->pci, false);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = drv_pci_device_config_read16(controller->pci, XHCI_PCI_COMMAND,
					     &command);
	if (error != 0)
		return error;

	/* Returns the computed result. */
	return (command & XHCI_PCI_COMMAND_MASTER) == 0 ? 0 : EIO;
}

/* Takes the controller off the bus and out of interrupt service. */
static int
xhci_pci_quiesce(
	struct xhci_controller *controller)
{
	uint16_t command;
	int error;

	/* Checks the operation status. */
	error = drv_pci_device_config_read16(controller->pci, XHCI_PCI_COMMAND,
					     &command);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = drv_pci_device_config_write16(
		controller->pci, XHCI_PCI_COMMAND,
		(uint16_t)(command & ~XHCI_PCI_COMMAND_ENABLE));
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = drv_pci_device_config_read16(controller->pci, XHCI_PCI_COMMAND,
					     &command);
	if (error != 0)
		return error;

	/* Returns the computed result. */
	return (command & XHCI_PCI_COMMAND_ENABLE) == 0 ? 0 : EIO;
}

/* Takes ownership of the controller away from the firmware. */
static void
xhci_legacy_release(
	struct xhci_controller *controller)
{
	uint32_t control;
	uint8_t owned;

	/* Checks the drv xhci region fits result. */
	if (!controller->legacy_claimed || controller->capability == NULL ||
	    !drv_xhci_region_fits(controller->mapping.size,
				  controller->legacy_offset, 8U)) {
		/* Returns the computed result. */
		return;
	}
	control = rd32(controller->capability, controller->legacy_offset + 4U);
	control = drv_xhci_legacy_control_restore(control,
						  controller->legacy_control);
	wr32(controller->capability, controller->legacy_offset + 4U, control);
	owned = rd8(controller->capability, controller->legacy_offset + 3U);
	wr8(controller->capability, controller->legacy_offset + 3U,
	    owned & (uint8_t)~1U);
	controller->legacy_claimed = 0;
}

/* Gives every PCI resource this driver claimed back. */
static int
xhci_pci_release(
	struct xhci_controller *controller)
{
	int error, bar_error = 0, master_error = 0, quiesce_error;

	/* Handles the controller condition. */
	if (controller->pci_state_saved || controller->bar_mapped)
		master_error = xhci_bus_master_disable(controller);
	if (master_error != 0) {
		kern_logf("xhci: PCI bus-master disable failed (%d)\n",
			   master_error);

		/* Returns the computed result. */
		return master_error;
	}

	xhci_legacy_release(controller);

	/* Handles the controller condition. */
	if (controller->bar_mapped) {
		drv_pci_device_unmap_bar(controller->pci, &controller->mapping);
		controller->bar_mapped = 0;
	}

	/* Checks the operation status. */
	bar_error = xhci_restore_bar(controller);
	if (bar_error != 0) {
		kern_logf("xhci: BAR0 restore failed (%d)\n", bar_error);

		/* Checks the operation status. */
		quiesce_error = xhci_pci_quiesce(controller);
		if (quiesce_error != 0) {
			kern_logf("xhci: PCI quiesce after BAR failure failed "
				   "(%d)\n",
				   quiesce_error);
		}

		/* Returns the computed result. */
		return bar_error;
	}

	/* Handles the controller condition. */
	if (controller->pci_state_saved) {
		/* Checks the operation status. */
		error = drv_pci_device_restore_enable_state(
			controller->pci, &controller->pci_enable_state);
		if (error != 0) {
			kern_logf("xhci: PCI command restore failed (%d)\n",
				   error);

			/* Checks the operation status. */
			quiesce_error = xhci_pci_quiesce(controller);
			if (quiesce_error != 0) {
				kern_logf("xhci: PCI command failure quiesce "
					   "failed (%d)\n",
					   quiesce_error);
			}

			/* Failed. */
			return error;
		}

		controller->pci_state_saved = 0;
	}

	/* Handles the controller condition. */
	if (controller->bar_claimed) {
		drv_pci_device_release_bar(controller->pci, 0);
		controller->bar_claimed = 0;
	}

	/* Succeeded. */
	return 0;
}

/* Counts first entry into retained controller ownership, not retained bytes. */
static void
xhci_mark_quarantined(
	struct xhci_controller *controller)
{
	/* Handles the controller condition. */
	if (!controller->quarantined)
		io_stats_record(IO_XHCI_QUARANTINE, 0);
	controller->quarantined = 1;
}

/* Quarantines the controller and records what went wrong. */
static void
xhci_quarantine(
	struct xhci_controller *controller,
	const char *stage,
	int error)
{
	/* Handles the controller condition. */
	if (!controller->quarantined) {
		xhci_mark_quarantined(controller);
		drv_pci_device_set_driver_data(controller->pci, controller);
		controller->next = controllers;
		controllers = controller;
	}

	kern_logf("xhci: attach quarantined at %s (%d); controller ownership "
		   "retained\n",
		   stage, error);
}

static struct xhci_ring *
xhci_stream_ring(struct xhci_endpoint *endpoint, unsigned stream)
{
	if (endpoint->maximum_stream_id == 0)
		return stream == 0 ? &endpoint->ring : NULL;
	if (stream == 0 || stream > endpoint->maximum_stream_id)
		return NULL;
	return &endpoint->streams[stream - 1];
}

/* Caller has either never published the array or completed checked drop/disable. */
static void
xhci_streams_free(struct xhci_controller *c, struct xhci_endpoint *endpoint)
{
	unsigned i;

	for (i = 0; i < 3; i++)
		ring_free(c, &endpoint->streams[i]);
	if (endpoint->stream_contexts.address != NULL)
		drv_dma_free_coherent(c->hcd.dma, &endpoint->stream_contexts);
	kern_memset(&endpoint->stream_contexts, 0, sizeof(endpoint->stream_contexts));
	endpoint->maximum_stream_id = 0;
}

/* Takes the memory one transfer or command ring lives in. */
static int
ring_alloc(
	struct xhci_controller *c,
	struct xhci_ring *r)
{
	int e = drv_dma_alloc_coherent(c->hcd.dma, 4096U, 64U, &r->dma);

	/* Handles the e condition. */
	if (e)
		return e;
	kern_memset(r->dma.address, 0, 4096U);
	r->trbs = r->dma.address;
	r->enqueue = 0;
	r->cycle = 1;

	/* Succeeded. */
	return 0;
}
/* Gives a ring's memory back. */
static void
ring_free(
	struct xhci_controller *c,
	struct xhci_ring *r)
{
	/* Handles the r condition. */
	if (r->dma.address)
		drv_dma_free_coherent(c->hcd.dma, &r->dma);
	kern_memset(r, 0, sizeof(*r));
}

/* Appends one descriptor to a ring, wrapping at its end. */
static uint64_t
ring_push(
	struct xhci_ring *r,
	uint64_t parameter,
	uint32_t status,
	uint32_t control)
{
	struct xhci_trb *t = &r->trbs[r->enqueue];
	uint64_t trb_address =
		r->dma.device_address + (uint64_t)r->enqueue * sizeof(*t);
	uint32_t cycle;

	/* The producer's cycle bit, or, for a held first TRB, the one that reads as empty. */
	cycle = 0;
	if (r->cycle)
		cycle = XHCI_TRB_CYCLE;
	if (r->hold_first) {
		cycle ^= XHCI_TRB_CYCLE;
		r->hold_first = 0;
		r->held = 1;
		r->held_index = r->enqueue;
	}

	/* Fills the block before the cycle bit hands it over. */
	t->parameter_low = (uint32_t)parameter;
	t->parameter_high = (uint32_t)(parameter >> 32);
	t->status = status;
	kern_io_write_barrier();
	t->control = control | cycle;
	kern_io_write_barrier();

	/* Handles the r condition. */
	if (++r->enqueue == XHCI_RING_TRBS - 1U) {
		t = &r->trbs[r->enqueue];
		t->parameter_low = (uint32_t)r->dma.device_address;
		t->parameter_high = (uint32_t)(r->dma.device_address >> 32);
		t->status = 0;
		kern_io_write_barrier();
		t->control = XHCI_TRB_TYPE(6) | 0x2U |
			     (control & XHCI_TRB_CHAIN) | (r->cycle ? 1U : 0U);
		kern_io_write_barrier();
		r->enqueue = 0;
		r->cycle ^= 1U;
	}

	/* Returns the computed result. */
	return trb_address;
}

/*
 * Hands over a TD whose first TRB ring_push held back: every later TRB is
 * already in place, so flipping the first one's cycle bit gives the
 * controller the whole TD at once (as Linux's giveback_first_trb does).
 */
static void
ring_release_held(
	struct xhci_ring *r)
{
	struct xhci_trb *t;

	/* Nothing was held. */
	if (!r->held)
		return;

	/* Orders the TD's later TRBs before the bit that hands the first over. */
	t = &r->trbs[r->held_index];
	kern_io_write_barrier();
	t->control ^= XHCI_TRB_CYCLE;
	kern_io_write_barrier();
	r->held = 0;
}

/* Publishes the protected event cursor and ends a batch only when requested. */
static void
xhci_event_dequeue_publish_locked(
	struct xhci_controller *c,
	unsigned clear_busy)
{
	uint64_t dequeue;

	/* Returns consumed descriptors while retaining EHB during an IRQ batch. */
	dequeue = c->event_memory.device_address;
	dequeue += (uint64_t)c->event_dequeue * sizeof(struct xhci_trb);

	/* Only the batch owner may reopen interrupt notification. */
	if (clear_busy != 0U)
		dequeue |= 8U;
	wr64(c->runtime, XHCI_ERDP, dequeue);

	/* Completes an EHB acknowledgement before the PCI dispatcher issues EOI. */
	if (clear_busy != 0U)
		(void)rd32(c->runtime, XHCI_ERDP);
}

/* Takes one DMA event without prematurely ending the IRQ consumer's batch. */
static int
event_take(
	struct xhci_controller *c,
	struct xhci_trb *out)
{
	const volatile struct xhci_trb *event;
	uint32_t control;

	/* Samples the producer's cycle before consuming the published descriptor. */
	event = &c->events[c->event_dequeue];
	control = event->control;
	if ((control & XHCI_TRB_CYCLE) != c->event_cycle)
		return 0;
	kern_io_read_barrier();

	/* Copies controller-owned words only after the producer's publication. */
	out->parameter_low = event->parameter_low;
	out->parameter_high = event->parameter_high;
	out->status = event->status;
	out->control = control;

	/* Starts the next ring generation after its last descriptor. */
	c->event_dequeue++;
	if (c->event_dequeue == XHCI_RING_TRBS) {
		c->event_dequeue = 0;
		c->event_cycle ^= 1U;
	}

	/* Returns ring capacity without clearing the handler-busy notification. */
	xhci_event_dequeue_publish_locked(c, 0U);

	/* Succeeded: the caller owns a copied event and the cursor advanced. */
	return 1;
}

/*
 * Takes the lock that serializes event handling, with interrupts off.
 *
 * xhci_irq takes it too, so a thread that held it with interrupts on
 * could be interrupted by the controller's interrupt on its own CPU, and
 * the handler would wait for it there forever with interrupts off.  The
 * interrupts stay off until event_unlock(), which turns them on again
 * only if they were on here.
 */
static void
event_lock(
	struct xhci_controller *c)
{
	bool enabled;

	/* Turns the interrupts off before the lock can be held. */
	enabled = kern_irq_disable();

	/* Waits for the holder on another CPU to give it up. */
	while (__atomic_exchange_n(&c->event_busy, 1U, __ATOMIC_ACQUIRE))
		kern_compiler_barrier();

	/* Remembers the interrupt state for the release. */
	c->event_irq_enabled = enabled;
}

/* Gives that lock back, and the interrupts as they were when it was taken. */
static void
event_unlock(
	struct xhci_controller *c)
{
	bool enabled;

	/* Reads the state before another CPU can take the lock and change it. */
	enabled = c->event_irq_enabled;
	__atomic_store_n(&c->event_busy, 0U, __ATOMIC_RELEASE);

	/* Turns the interrupts on again only if they were on. */
	if (enabled)
		kern_irq_enable();
}

/*
 * Writes interrupter 0's IMAN from the driver's own state.
 *
 * IE is on while the controller runs; IP is cleared only when acknowledge
 * is set.  The caller holds event_lock.
 */
static void
xhci_interrupter_write_locked(
	struct xhci_controller *c,
	unsigned acknowledge)
{
	uint32_t value;

	/* Enables the interrupter unless the controller is quiesced. */
	value = 0U;
	if (c->interrupter_enabled != 0U)
		value |= 2U;
	if (acknowledge != 0U)
		value |= 1U;

	wr32(c->runtime, 0x20U, value);

	/* Flushes posted IP/IE changes before interrupt delivery resumes. */
	(void)rd32(c->runtime, 0x20U);
}

/* Hands a root port change to the worker thread. */
static void
port_change_defer(
	struct xhci_controller *c)
{
	/* Before the first scan the ports have no owner to tell. */
	if (!__atomic_load_n(&c->root_ready, __ATOMIC_ACQUIRE))
		return;

	/* Wakes the port worker, when there is one, to look at the port change. */
	xhci_port_wake(c, 0);
}

/* Reports the descriptor address an event refers to. */
static uint64_t
xhci_event_pointer(
	const struct xhci_trb *event)
{
	/* Returns the computed result. */
	return (uint64_t)event->parameter_low |
	       ((uint64_t)event->parameter_high << 32);
}

/* Runs one controller command and reports its full result. */
static int
command_ex(
	struct xhci_controller *c,
	uint64_t parameter,
	uint32_t status,
	uint32_t control,
	unsigned *slot,
	unsigned *completion)
{
	int available;
	struct xhci_trb event;
	unsigned n;
	unsigned type;
	uint64_t command_address;
	uint64_t counter_start;
	uint64_t counter_now;
	uint64_t counter_frequency;
	uint64_t sample_frequency;
	uint64_t tick_start;
	uint64_t tick_now;
	uint64_t event_pointer;
	uint64_t tick_limit;
	bool enabled;
	bool have_counter;
	bool counter_sampled;
	int command_error;
	int matches;
	int expired;
	unsigned command_owner;
	unsigned irq_owner;
	uint32_t controller_fault;

	/* Saves the caller's IRQ state before claiming command ownership. */
	enabled = kern_irq_disable();
	command_error = ETIMEDOUT;

	/* Initializes the optional completion-code output. */
	if (completion)
		*completion = 0;

	/* Waits for exclusive ownership of the command ring. */
	for (;;) {
		command_owner =
		    __atomic_exchange_n(&c->command_busy, 1U, __ATOMIC_ACQUIRE);
		if (command_owner == 0U)
			break;

		/* Restores the caller's permitted interrupt delivery. */
		if (enabled)
			kern_irq_enable();
		kern_thread_yield();
		enabled = kern_irq_disable();
	}

	/* Refuses a controller whose command or DMA ownership is unresolved. */
	controller_fault =
	    __atomic_load_n(&c->irq_fault_status, __ATOMIC_ACQUIRE);
	if (c->dma_quiesced ||
	    c->command_failed ||
	    controller_fault != 0U) {
		__atomic_store_n(&c->command_busy, 0U, __ATOMIC_RELEASE);

		/* Restores the caller's permitted interrupt delivery. */
		if (enabled)
			kern_irq_enable();

		/* Refuses another command while the controller retains unresolved DMA. */
		return EIO;
	}

	/*
	 * The interrupter stays enabled while this command polls.  The poll
	 * and xhci_irq share the event-ring consumer under event_lock, and
	 * the handler hands a matching Command Completion over through
	 * command_event.  Masking IE here and restoring it afterwards lost
	 * events: an event posted after the last poll left EHB set
	 * with no interrupt, and QEMU's xHCI unuses the MSI-X vector on IE=0
	 * and re-raises IP on IE=1 before it uses the vector again, so that
	 * interrupt was dropped and the ring stalled until the next command.
	 */
	command_address = ring_push(&c->command, parameter, status, control);

	/* Publishes the descriptor identity before IRQ can consume its completion. */
	event_lock(c);

	c->command_address = command_address;
	c->command_event_ready = 0;

	event_unlock(c);

	/* Starts one deadline before publishing the command to the device. */
	counter_start = 0;
	counter_frequency = 0;
	have_counter =
	    kern_rtc_read_counter(&counter_start, &counter_frequency);

	/* A counter without a frequency cannot express an elapsed deadline. */
	if (counter_frequency == 0)
		have_counter = false;

	/* Captures the fallback deadline even if the counter is unavailable. */
	tick_start = clock_ticks();
	tick_limit = kern_ms_to_ticks(XHCI_COMMAND_WAIT_SECONDS * 1000U);

	/* Allows the IRQ consumer to hand back completions while this owner waits. */
	if (enabled)
		kern_irq_enable();

	/* Publishes the command before polling its completion. */
	xhci_ring_doorbell(c, 0, 0);

	/*
	 * Bounds completion by elapsed time even when the caller cannot enable
	 * IRQ.  Once the time is up the ring is still read until it is empty:
	 * the doorbell write itself may have taken the whole wait (an emulated
	 * controller runs the command inside it, and stopping an endpoint
	 * there waits for the device's outstanding request, such as a slow
	 * cache flush), and a completion already posted is not a timeout.
	 */
	expired = 0;
	for (n = 0; n < XHCI_TIMEOUT; n++) {
		/* Chooses an IRQ-independent clock when the HAL supplies one. */
		if (have_counter) {
			/* Treats a lost or changed time base as an expired wait. */
			counter_sampled = kern_rtc_read_counter(
			    &counter_now,
			    &sample_frequency);
			if (!counter_sampled ||
			    sample_frequency != counter_frequency) {
				expired = 1;
			} else if ((counter_now - counter_start) / counter_frequency >=
			    XHCI_COMMAND_WAIT_SECONDS) {
				/* Limits a missing completion to the same elapsed wait on every CPU. */
				expired = 1;
			}
		} else {
			/* Uses scheduler time where a hardware counter is unavailable. */
			tick_now = clock_ticks();
			if (tick_now - tick_start >= tick_limit)
				expired = 1;
		}

		/* Lets init and networking run between short event-ring critical sections. */
		if (enabled) {
			kern_thread_yield();
			(void)kern_irq_disable();
		}

		/* Serializes polling and fault publication against the controller IRQ. */
		event_lock(c);

		/* Refuses event DMA after the IRQ observed a controller fault. */
		controller_fault =
		    __atomic_load_n(&c->irq_fault_status, __ATOMIC_ACQUIRE);
		if (controller_fault != 0U) {
			command_error = EIO;
			event_unlock(c);
			break;
		}

		/* Takes the IRQ handoff before polling another hardware event. */
		if (c->command_event_ready) {
			event = c->command_event;
			c->command_event_ready = 0;
			available = 1;
		} else {
			available = event_take(c, &event);
		}

		/* Claims transfer ownership before releasing the shared event lock. */
		type = available ? (event.control >> 10) & 0x3fU : 0;
		if (available && type == 32U)
			(void)transfer_claim(c, &event);

		/* Leaves a competing IRQ batch in charge of its own final EHB clear. */
		irq_owner = __atomic_load_n(&c->irq_busy, __ATOMIC_ACQUIRE);
		if (available && irq_owner == 0U)
			xhci_event_dequeue_publish_locked(c, 1U);

		event_unlock(c);

		/* Reopens IRQ delivery before inspecting or waiting for the next event. */
		if (enabled)
			kern_irq_enable();

		/* Waits for the next event when the ring is empty, unless the time is up. */
		if (!available) {
			if (expired != 0)
				break;
			continue;
		}

		/* Defers claimed transfer callbacks until the command gate is open; isochronous ones go now. */
		if (type == 32U) {
			xhci_isoch_drain(c);
			xhci_isoch_kick(c);
			continue;
		}

		/* Wakes the port worker for a root-port state change. */
		if (type == 34U) {
			port_change_defer(c);
			continue;
		}

		/* Only a command completion can retire this command. */
		if (type != 33U)
			continue;

		/* Rejects a completion for another descriptor. */
		event_pointer = xhci_event_pointer(&event);
		matches = drv_xhci_command_completion_matches(
		    command_address,
		    event_pointer);
		if (!matches) {
			kern_logf("xhci: ignored command completion for "
				  "%x:%x, expected %x:%x\n",
				  event.parameter_high,
				  event.parameter_low,
				  (uint32_t)(command_address >> 32),
				  (uint32_t)command_address);
			continue;
		}

		/* Publishes the optional slot identity from the matching completion. */
		if (slot)
			*slot = event.control >> 24;

		/* Publishes the controller's completion code when requested. */
		if (completion)
			*completion = (event.status >> 24) & 0xffU;

		/* Reports the controller's refusal while retaining normal ring ownership. */
		command_error = ((event.status >> 24) & 0xffU) == 1U ? 0 : EIO;
		if (command_error) {
			kern_logf("xhci: command %u failed, completion=%u\n",
				  (control >> 10) & 0x3fU,
				  (event.status >> 24) & 0xffU);
		}

		break;
	}

	/*
	 * Events left behind the Command Completion stay on the ring for
	 * xhci_irq: the ERDP write that took the completion made the
	 * controller raise their interrupt again, and it is served once this
	 * CPU enables interrupts below.
	 */
	(void)kern_irq_disable();
	event_lock(c);

	c->command_address = 0;
	c->command_event_ready = 0;

	event_unlock(c);

	/* Blocks reuse of a ring whose last command was never completed. */
	controller_fault =
	    __atomic_load_n(&c->irq_fault_status, __ATOMIC_ACQUIRE);

	/* A fault observed at retirement invalidates even a matching completion. */
	if (controller_fault != 0U)
		command_error = EIO;

	/* Keeps unresolved or faulted command DMA from being reused. */
	if (command_error == ETIMEDOUT || controller_fault != 0U)
		c->command_failed = 1;
	__atomic_store_n(&c->command_busy, 0U, __ATOMIC_RELEASE);

	/* Restores the caller's permitted interrupt delivery. */
	if (enabled)
		kern_irq_enable();

	/*
	 * Transfer Events consumed while polling are claimed before event_lock
	 * is released, but callbacks are deferred until the command gate is
	 * open.
	 */
	xhci_completion_drain(c);

	/* Records the uncompleted command and the retained hardware state. */
	if (command_error == ETIMEDOUT) {
		kern_logf("xhci: command %u timed out\n",
			  (control >> 10) & 0x3fU);
		xhci_command_timeout_report(c);
	}

	/* Reports the command failure without releasing controller-owned DMA. */
	if (command_error != 0)
		return command_error;

	/* Succeeded: the caller receives the matching command completion. */
	return 0;
}

/* Runs one controller command. */
static int
command(
	struct xhci_controller *c,
	uint64_t parameter,
	uint32_t status,
	uint32_t control,
	unsigned *slot)
{
	int error;

	/* Obtains the command ex result. */
	error = command_ex(c, parameter, status, control, slot, NULL);

	/* Returns the computed result. */
	return error;
}

/* Takes ownership of the controller from the firmware. */
static int
ownership(
	struct xhci_controller *c)
{
	uint32_t control;
	uint8_t owned;
	unsigned count;
	uint32_t cap;
	unsigned id;
	unsigned next;
	int step;
	uint32_t hcc = rd32(c->capability, 0x10U);
	unsigned offset = ((hcc >> 16) & 0xffffU) * 4U;

	/* Checks the drv xhci region fits result. */
	if (offset != 0 && (offset < 0x20U ||
			    !drv_xhci_region_fits(c->mapping.size, offset, 4U))) {
		/* Failed. */
		return EIO;
	}
	/* Continue while the operation condition remains true. */
	while (offset != 0) {
		cap = rd32(c->capability, offset);

		/* Handles the id condition. */
		id = cap & 0xffU;
		if (id == 0U || id == 0xffU)
			return EIO;

		/* Handles the id condition. */
		if (id == 1U) {
			/* Classifies the current input character. */
			if (c->legacy_claimed)
				return EIO;

			/* Checks the drv xhci region fits result. */
			if (!drv_xhci_region_fits(c->mapping.size, offset, 8U))
				return EIO;
			c->legacy_offset = offset;
			c->legacy_control = rd32(c->capability, offset + 4U);
			owned = rd8(c->capability, offset + 3U);
			wr8(c->capability, offset + 3U, owned | 1U);
			c->legacy_claimed = 1;
			/* Process each remaining element. */
			for (count = 0; count < XHCI_TIMEOUT; count++) {
				/* Checks the drv xhci legacy ownership ready result. */
				if (drv_xhci_legacy_ownership_ready(
					    rd8(c->capability, offset + 2U),
					    rd8(c->capability, offset + 3U)))
					break;
			}

			/* Checks the remaining item count. */
			if (count == XHCI_TIMEOUT) {
				xhci_legacy_release(c);

				/* Failed. */
				return ETIMEDOUT;
			}

			control = rd32(c->capability, offset + 4U);
			wr32(c->capability, offset + 4U,
			     drv_xhci_legacy_control_disable(control));

			/* Checks the rd32 result. */
			if ((rd32(c->capability, offset + 4U) &
			     DRV_XHCI_LEGACY_SMI_ENABLE) != 0) {
				xhci_legacy_release(c);

				/* Failed. */
				return EIO;
			}
		}

		/* Handles the step condition. */
		step = drv_xhci_extended_capability_next(c->mapping.size,
							 offset, cap, &next);
		if (step < 0)
			return EIO;

		/* Handles the step condition. */
		if (step == 0)
			return 0;
		offset = next;
	}

	/* Succeeded. */
	return 0;
}

/* Fills in the slot context that describes a device. */
static void
fill_slot(
	struct xhci_controller *c,
	struct xhci_device *d,
	void *context,
	unsigned entries)
{
	uint32_t *w = context;

	kern_memset(context, 0, c->context_size);
	w[0] = (d->route & 0xfffffU) | ((d->speed_id & 15U) << 20) |
	    ((d->hub ? d->hub_mtt : d->tt_multi) ? 1U << 25 : 0U) |
	    (d->hub ? 1U << 26 : 0U) | ((entries & 31U) << 27);
	w[1] = (d->root_port << 16) | ((d->hub_ports & 255U) << 24);
	w[2] = (d->tt_slot & 255U) | ((d->tt_port & 255U) << 8) |
	    ((d->hub_ttt & 3U) << 16);
}

/* Fills in the endpoint context that describes one endpoint. */
static void
fill_endpoint(
	struct xhci_controller *c,
	void *context,
	struct xhci_endpoint *ep,
	const struct drv_xhci_endpoint_context_words *encoded)
{
	uint32_t *w = context;
	uint64_t dequeue = ep->ring.dma.device_address +
			   (uint64_t)ep->ring.enqueue * sizeof(struct xhci_trb);

	/* Points the endpoint context at the ring it drives. */
	dequeue |= ep->ring.cycle ? 1U : 0U;
	kern_memset(context, 0, c->context_size);
	w[0] = encoded->word0;
	if (ep->maximum_stream_id != 0) {
		/* MaxPStreams=1 gives four primary slots; LSA forbids secondary arrays. */
		w[0] |= (1U << 10) | (1U << 15);
		dequeue = ep->stream_contexts.device_address;
	}
	w[1] = encoded->word1;
	w[2] = (uint32_t)dequeue;
	w[3] = (uint32_t)(dequeue >> 32);
	w[4] = encoded->word4;
}

/* Takes the controller's device state behind a USB device. */
static struct xhci_device *
xhci_usb_device(
	struct drv_usb_device *u)
{
	struct xhci_device *device;

	device = (struct xhci_device *)drv_usb_device_hcd_data(u, 0);

	/* Returns the computed result. */
	return device != NULL && device->usb == u ? device : NULL;
}

/* Finds the device that occupies one slot of the controller. */
static struct xhci_device *
xhci_slot_device_locked(
	struct xhci_controller *c,
	unsigned slot)
{
	struct xhci_device *device;

	/* Process each linked entry. */
	for (device = c->devices; device != NULL; device = device->next) {
		/* Handles the device condition. */
		if (device->slot == slot)
			return device;
	}

	/* Reports that no result is available. */
	return NULL;
}

/*
 * Finds the queued request an event belongs to, by the TRB it names, and
 * where that request stands in its endpoint's queue (0: the head).
 */
static struct xhci_request *
xhci_event_request_locked(
	struct xhci_controller *c,
	const struct xhci_trb *event,
	unsigned *trb_offset,
	unsigned *position)
{
	struct drv_xhci_queue_td tds[DRV_XHCI_QUEUE_MAX];
	enum drv_xhci_queue_match match;
	struct xhci_device *device;
	struct xhci_endpoint *endpoint;
	struct xhci_request *request;
	struct xhci_request *head;
	struct xhci_ring *ring;
	uint64_t pointer = (uint64_t)event->parameter_low |
			   ((uint64_t)event->parameter_high << 32);
	unsigned slot = event->control >> 24;
	unsigned dci = (event->control >> 16) & 31U;
	unsigned index;

	/* Only a transfer endpoint's event names a request. */
	*trb_offset = 0;
	*position = 0;
	if (dci == 0 || dci >= 32U)
		return NULL;

	/* The slot's device and its endpoint. */
	device = xhci_slot_device_locked(c, slot);
	if (device == NULL)
		return NULL;
	endpoint = &device->endpoints[dci];

	/* An endpoint with nothing queued, or a head not on its own ring, has no request for the event. */
	head = endpoint->active;
	if (head == NULL || head->device != device ||
	    head->endpoint != endpoint || head->ring == NULL)
		return NULL;
	ring = xhci_stream_ring(endpoint, head->stream_id);
	if (head->ring != ring)
		return NULL;

	/* Lists where the queued TDs lie, from the head; they share the head's ring. */
	for (index = 0; index < endpoint->queue.count; index++) {
		request = drv_xhci_queue_at(&endpoint->queue, index);
		if (request == NULL || request->ring != head->ring)
			return NULL;
		tds[index].first_trb = request->first_trb;
		tds[index].trb_count = request->trb_count;
	}

	/* Matches the event's slot, endpoint and TRB against them. */
	match = drv_xhci_queue_match(
		head->ring->dma.device_address,
		XHCI_RING_TRBS,
		head->slot,
		head->dci,
		tds,
		endpoint->queue.count,
		pointer,
		slot,
		dci,
		position,
		trb_offset);
	if (match == DRV_XHCI_QUEUE_MATCH_NONE)
		return NULL;

	/* Succeeded: the request at that position. */
	request = drv_xhci_queue_at(&endpoint->queue, *position);
	return request;
}

/*
 * Puts a request behind those queued on its endpoint so that events can
 * be matched against it; EBUSY when the endpoint already has depth
 * requests or its ring has no room for the request's TD.
 */
static int
xhci_request_publish_locked(
	struct xhci_controller *c,
	struct xhci_request *request,
	unsigned depth)
{
	struct xhci_endpoint *endpoint = request->endpoint;
	enum drv_xhci_queue_admission admission;
	unsigned used;
	int pushed;

	/* The TRB places the TDs already queued take. */
	used = 0;
	if (endpoint->active != NULL) {
		used = drv_xhci_queue_ring_used(
			XHCI_RING_TRBS,
			endpoint->active->first_trb,
			request->ring->enqueue,
			endpoint->queue.count);
	}

	/* Admits the TD by the endpoint's depth and the ring's room. */
	admission = drv_xhci_queue_admit(
		XHCI_RING_TRBS,
		endpoint->queue.count,
		depth,
		used,
		request->trb_count);
	if (admission != DRV_XHCI_QUEUE_ADMIT)
		return EBUSY;

	/* The count of queued requests can never wrap. */
	if (c->active_count == UINT_MAX)
		__builtin_trap();

	/* Queues the request; the head stays the oldest. */
	pushed = drv_xhci_queue_push(&endpoint->queue, request);
	if (pushed != 0)
		__builtin_trap();
	request->queued = 1U;
	endpoint->active = drv_xhci_queue_at(&endpoint->queue, 0);
	c->active_count++;

	/* Succeeded. */
	return 0;
}

/* Takes a request out of its endpoint's queue, wherever it stands; 1 when it was queued. */
static int
xhci_request_unlink_locked(
	struct xhci_controller *c,
	struct xhci_request *request)
{
	struct xhci_endpoint *endpoint = request->endpoint;
	int removed;

	/* A request not queued has nothing to take out. */
	if (!request->queued)
		return 0;

	/* The queue and the count must agree that it is there. */
	removed = drv_xhci_queue_remove(&endpoint->queue, request);
	if (!removed || c->active_count == 0)
		__builtin_trap();

	/* The next request, if any, becomes the head. */
	request->queued = 0;
	endpoint->active = drv_xhci_queue_at(&endpoint->queue, 0);
	c->active_count--;

	/* Succeeded: it was queued. */
	return 1;
}

/*
 * Ends one owner's hold of an endpoint.  recovering counts the owners: one
 * at a time, except that a STALL of a queued endpoint's head may join a
 * submit still building a TD behind it.
 */
static void
xhci_recovery_leave_locked(
	struct xhci_controller *c,
	struct xhci_endpoint *endpoint)
{
	/* A leave without a hold is a broken ownership. */
	if (endpoint->recovering == 0 ||
	    c->endpoint_recoveries_busy == 0)
		__builtin_trap();
	endpoint->recovering--;
	c->endpoint_recoveries_busy--;
}

/* Asks whether any endpoint of a device is still recovering. */
static int
xhci_device_recovery_busy_locked(
	const struct xhci_device *device)
{
	unsigned dci;

	/* Process each element required by the operation. */
	for (dci = 1; dci < 32U; dci++) {
		/* Handles the device condition. */
		if (device->endpoints[dci].recovering)
			return 1;
	}

	/* Succeeded. */
	return 0;
}

/* Asks whether any request of a device is still outstanding. */
static int
xhci_device_request_busy_locked(
	const struct xhci_device *device)
{
	unsigned dci;
	int busy;

	/* Process each element required by the operation. */
	for (dci = 1; dci < 32U; dci++) {
		/* Handles the active availability. */
		if (device->endpoints[dci].active != NULL)
			return 1;

		/* An isochronous FIFO, or its owner at work. */
		busy = xhci_isoch_busy_locked(&device->endpoints[dci]);
		if (busy)
			return 1;
	}

	/* Succeeded. */
	return 0;
}

/* Gives up the control endpoint a device was addressed through. */
static void
xhci_default_owner_release(
	struct xhci_controller *c,
	struct xhci_device *d)
{
	unsigned expected;

	/* Handles the d availability. */
	if (d == NULL || !d->default_owned)
		return;

	/* Checks the hal atomic compare exchange acq rel result. */
	expected = d->slot;
	if (atomic_raw_compare_exchange(&c->default_slot, &expected,
						0U))
		d->default_owned = 0;
}

/* Gives every resource a device held back. */
static void
xhci_device_release(
	struct drv_usb_hcd *h,
	struct xhci_device *d)
{
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device **link;
	unsigned i;
	unsigned long irq;

	/* Handles the d availability. */
	if (d == NULL || !d->slot_disabled) {
		kern_logf(
			"xhci: refusing device release before Disable Slot\n");

		/* Returns the computed result. */
		return;
	}

	xhci_default_owner_release(c, d);

	/* Checks the xhci device request busy locked result. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (xhci_device_request_busy_locked(d) ||
	    xhci_device_recovery_busy_locked(d) || d->completions_busy != 0) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		kern_logf("xhci: slot %u release crossed an active ownership "
			   "boundary\n",
			   d->slot);
		__builtin_trap();
	}

	/* Checks the xhci usb device result. */
	if (xhci_usb_device(d->usb) == d)
		(void)drv_usb_device_set_hcd_data(d->usb, 0, 0);
	/* Process each linked entry. */
	for (link = &c->devices; *link != NULL; link = &(*link)->next) {
		/* Handles the link condition. */
		if (*link == d) {
			*link = d->next;
			break;
		}
	}

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Handles the address availability. */
	if (c->dcbaa.address != NULL && d->slot <= c->max_slots) {
		((uint64_t *)c->dcbaa.address)[d->slot] = 0;
		kern_io_write_barrier();
	}

	/* Process each element required by the operation. */
	for (i = 1; i < 32; i++) {
		ring_free(c, &d->endpoints[i].ring);
		xhci_streams_free(c, &d->endpoints[i]);
		kern_free(d->endpoints[i].isoch);
		d->endpoints[i].isoch = NULL;
	}

	/* Handles the address availability. */
	if (d->input_context.address != NULL)
		drv_dma_free_coherent(h->dma, &d->input_context);

	/* Handles the address availability. */
	if (d->output_context.address != NULL)
		drv_dma_free_coherent(h->dma, &d->output_context);
	kern_free(d);
}

/*
 * Places a device in the tree for its slot context: the root port its path
 * starts at, the route string of the hub ports below that (the port on the
 * hub nearest the root in the lowest nibble), its speed, and, for a low- or
 * full-speed device below a high-speed hub, that hub's slot and the port
 * its path enters it by.  A device on a root port takes its speed from the
 * port; one below a hub has it from the hub's port status.
 */
static int
xhci_device_place(
	struct xhci_controller *c,
	struct xhci_device *d)
{
	struct drv_usb_device *walk;
	struct drv_usb_device *parent;
	struct xhci_device *hub;
	unsigned ports[5];
	unsigned depth;
	unsigned index;
	unsigned port;
	uint32_t portsc;

	/* Collects the hub ports from the device up to the root port. */
	depth = 0;
	walk = d->usb;
	for (;;) {
		parent = drv_usb_device_parent(walk);
		if (parent == NULL)
			return EINVAL;
		if (drv_usb_device_parent(parent) == NULL)
			break;
		if (depth == 5U)
			return EINVAL;
		ports[depth++] = drv_usb_device_port(walk);
		walk = parent;
	}
	d->root_port = drv_usb_device_port(walk);
	if (d->root_port == 0 || d->root_port > c->ports)
		return EINVAL;
	d->route = 0;
	for (index = 0; index < depth; index++) {
		port = ports[depth - 1U - index];
		d->route |= (uint32_t)(port > 15U ? 15U : port) << (4U * index);
	}

	/* A root device's speed is its port's; a hub's device had it reported. */
	if (depth == 0) {
		portsc = rd32(c->operational, XHCI_PORTSC(d->root_port - 1U));
		d->speed_id = drv_xhci_port_speed_id(portsc);
		if (portsc == UINT32_MAX || d->speed_id == 0)
			return EIO;
		return 0;
	}
	switch (drv_usb_device_speed(d->usb)) {
	case DRV_USB_SPEED_LOW:
		d->speed_id = 2;
		break;
	case DRV_USB_SPEED_FULL:
		d->speed_id = 1;
		break;
	case DRV_USB_SPEED_HIGH:
		d->speed_id = 3;
		break;
	default:
		d->speed_id = 4;
		break;
	}

	/* A slow device below a high-speed hub goes through that hub's TT. */
	if (d->speed_id == 1 || d->speed_id == 2) {
		walk = d->usb;
		for (parent = drv_usb_device_parent(walk);
		     parent != NULL && drv_usb_device_parent(parent) != NULL;
		     walk = parent, parent = drv_usb_device_parent(parent)) {
			if (drv_usb_device_speed(parent) != DRV_USB_SPEED_HIGH)
				continue;
			hub = xhci_usb_device(parent);
			if (hub == NULL)
				return EIO;
			d->tt_slot = hub->slot;
			d->tt_port = drv_usb_device_port(walk);
			d->tt_multi = hub->hub_mtt;
			break;
		}
	}
	return 0;
}

/*
 * Marks a device as a hub in its slot context, with its ports, TT think
 * time and multiple TTs, so that the controller can reach the devices
 * below it.  A Configure Endpoint with only the slot added carries it.
 */
static int
xhci_hub_configure(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u,
	unsigned ports,
	unsigned multi_tt,
	unsigned think_time)
{
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d = xhci_usb_device(u);
	uint32_t *control;
	uint8_t *input;
	int error;

	if (d == NULL || d->slot == 0)
		return ENODEV;
	error = xhci_operation_enter(c);
	if (error != 0)
		return error;
	d->hub = 1;
	d->hub_ports = ports;
	d->hub_mtt = d->speed_id == 3 && multi_tt != 0;
	d->hub_ttt = d->speed_id == 3 ? think_time & 3U : 0U;
	input = d->input_context.address;
	kern_memset(input, 0, 4096U);
	control = (uint32_t *)input;
	control[1] = 1U;
	fill_slot(c, d, input + c->context_size, d->context_entries);
	kern_io_write_barrier();
	error = command(c, d->input_context.device_address, 0,
	    XHCI_TRB_TYPE(12) | XHCI_TRB_SLOT(d->slot), NULL);
	xhci_operation_leave(c);
	return error;
}

/* Takes a slot for a newly attached device. */
static int
xhci_device_enable(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u)
{
	unsigned expected;
	unsigned completion;
	int disable_error;
	struct xhci_controller *c = hcd_controller(h);
	struct drv_xhci_endpoint_context_words endpoint_context;
	struct xhci_device *d;
	uint32_t *control;
	uint8_t *input;
	unsigned packet;
	unsigned long irq;
	int e;
	unsigned slot = 0;

	/* Checks the hal atomic load acquire result. */
	if (atomic_raw_load_acquire(&c->default_slot) != 0)
		return EBUSY;

	/* Checks the current descriptor. */
	d = kern_malloc(sizeof(*d));
	if (!d)
		return ENOMEM;
	kern_memset(d, 0, sizeof(*d));
	d->usb = u;

	/* Finds the root port, the route below it, the speed and any TT. */
	e = xhci_device_place(c, d);
	if (e != 0) {
		kern_free(d);

		/* Failed. */
		return e;
	}

	/* Checks the command result. */
	if ((e = command(c, 0, 0, XHCI_TRB_TYPE(9), &slot)) != 0 || slot == 0) {
		kern_free(d);

		/* Returns the computed result. */
		return e ? e : EIO;
	}

	d->slot = slot;

	/*
	 * Publish partial ownership immediately.  Every later failure must pass
	 * through checked Disable Slot before any controller-visible DMA is
	 * freed.
	 */
	irq = spin_lock_irqsave(&c->active_lock);

	d->next = c->devices;
	c->devices = d;
	(void)drv_usb_device_set_hcd_data(u, 0, (uintptr_t)d);

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Checks the drv dma alloc coherent result. */
	if ((e = drv_dma_alloc_coherent(h->dma, 4096U, 64U,
					&d->output_context)) != 0)
		goto fail;

	/* Checks the drv dma alloc coherent result. */
	if ((e = drv_dma_alloc_coherent(h->dma, 4096U, 64U,
					&d->input_context)) != 0)
		goto fail;

	/* Checks the ring alloc result. */
	if ((e = ring_alloc(c, &d->endpoints[1].ring)) != 0)
		goto fail;
	d->endpoints[1].dci = 1;
	d->endpoints[1].enabled = 1;
	kern_memset(d->output_context.address, 0, 4096U);
	kern_memset(d->input_context.address, 0, 4096U);
	((uint64_t *)c->dcbaa.address)[slot] = d->output_context.device_address;
	input = d->input_context.address;
	control = (uint32_t *)input;
	control[1] = 3U;
	fill_slot(c, d, input + c->context_size, 1);

	/* Checks the drv xhci endpoint context encode result. */
	/* Endpoint zero starts at 64-byte packets at full speed, as other systems' hosts start it (8 at low speed). */
	packet = drv_usb_device_speed(u) >= DRV_USB_SPEED_SUPER	 ? 512U
		 : drv_usb_device_speed(u) >= DRV_USB_SPEED_FULL ? 64U
								 : 8U;
	if (!drv_xhci_endpoint_context_encode(drv_usb_device_speed(u), 4U,
					      (uint16_t)packet, 0, NULL,
					      &endpoint_context)) {
		e = EINVAL;
		goto fail;
	}

	fill_endpoint(c, input + 2U * c->context_size, &d->endpoints[1],
		      &endpoint_context);

	/* Checks the hal atomic compare exchange acq rel result. */
	expected = 0;
	if (!atomic_raw_compare_exchange(&c->default_slot, &expected,
						 slot)) {
		e = EBUSY;
		goto fail;
	}

	d->default_owned = 1U;

	/* Handles the e condition. */
	e = command(c, d->input_context.device_address, 0,
		    XHCI_TRB_TYPE(11) | (1U << 9) | XHCI_TRB_SLOT(slot), NULL);
	if (e)
		goto fail;
	d->context_entries = 1;

	/* Succeeded. */
	return 0;
fail:
	completion = 0;
	disable_error =
		command_ex(c, 0, 0, XHCI_TRB_TYPE(10) | XHCI_TRB_SLOT(slot),
			   NULL, &completion);

	/* Checks the operation status. */
	if (disable_error == 0) {
		d->slot_disabled = 1;
		xhci_device_release(h, d);
	} else {
		kern_logf("xhci: slot %u enable rollback failed (%d, "
			   "completion=%u); contexts retained\n",
			   slot, disable_error, completion);
	}

	/* Returns the computed result. */
	return e;
}

/* Gives a device its bus address. */
static int
xhci_set_address(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u,
	unsigned address)
{
	int error;
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d = xhci_usb_device(u);
	const struct drv_usb_device_descriptor *descriptor;
	struct drv_xhci_ep0_context_words ep0;
	uint8_t *input;
	uint32_t *control;
	uint64_t dequeue;
	uint16_t packet;
	unsigned attempt;

	(void)address;

	/* Checks the current descriptor. */
	if (!d)
		return ENODEV;

	/* Checks the current descriptor. */
	if (d->quiescing)
		return ENODEV;
	/* Process each element required by the operation. */
	for (attempt = 0; attempt < 1000U; attempt++) {
		/* Checks the atomic raw load acquire result. */
		if (atomic_raw_load_acquire(&c->completion_busy) == 0)
			break;
		kern_thread_yield();
	}

	/* Handles the attempt condition. */
	if (attempt == 1000U)
		return EBUSY;

	/* Checks the drv xhci ep0 max packet size result. */
	descriptor = drv_usb_device_descriptor(u);
	if (descriptor == NULL ||
	    !drv_xhci_ep0_max_packet_size(drv_usb_device_speed(u),
					  descriptor->endpoint0_max_packet_size,
					  &packet)) {
		/* Failed. */
		return EIO;
	}
	dequeue = d->endpoints[1].ring.dma.device_address +
		  (uint64_t)d->endpoints[1].ring.enqueue *
			  sizeof(struct xhci_trb);
	dequeue |= d->endpoints[1].ring.cycle ? 1U : 0U;

	/* Checks the drv xhci ep0 context result. */
	if (!drv_xhci_ep0_context(packet, dequeue, &ep0))
		return EIO;
	input = d->input_context.address;
	kern_memset(input, 0, 4096U);
	control = (uint32_t *)input;
	control[1] = 3U;
	fill_slot(c, d, input + c->context_size, 1U);
	kern_memset(input + 2U * c->context_size, 0, c->context_size);
	kern_memcpy(input + 2U * c->context_size, ep0.words, sizeof(ep0.words));

	/* Checks the operation status. */
	error = command(c, d->input_context.device_address, 0,
			XHCI_TRB_TYPE(11) | XHCI_TRB_SLOT(d->slot), NULL);
	if (error == 0)
		xhci_default_owner_release(c, d);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Gives a device's slot back to the controller. */
static void
xhci_device_disable(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u)
{
	struct xhci_device *d = xhci_usb_device(u);

	/* Handles the d availability. */
	if (d == NULL)
		return;

	/* Checks the current descriptor. */
	if (!d->slot_disabled) {
		kern_logf("xhci: slot %u release requested before checked "
			   "teardown; retaining contexts\n",
			   d->slot);

		/* Returns the computed result. */
		return;
	}

	xhci_device_release(h, d);
}

/* Configures one endpoint of a device. */
static int
xhci_endpoint_enable(
	struct drv_usb_hcd *h,
	struct drv_usb_endpoint *usbep)
{
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d = xhci_usb_device(drv_usb_endpoint_device(usbep));
	struct drv_xhci_endpoint_context_words endpoint_context;
	struct xhci_endpoint *ep;
	const struct drv_usb_superspeed_endpoint_companion_descriptor
		*companion;
	const struct drv_usb_endpoint_descriptor *desc;
	struct drv_xhci_isoch *isoch;
	uint8_t *input;
	uint32_t *control;
	unsigned number, dci, entries, type;
	unsigned long irq;
	int ring_allocated = 0;
	int e;

	/* Checks the current descriptor. */
	if (!d)
		return ENODEV;
	desc = drv_usb_endpoint_descriptor(usbep);
	number = desc->address & 15U;

	/* Handles the dci condition. */
	dci = number * 2U + ((desc->address & DRV_USB_DIR_IN) ? 1U : 0U);
	if (dci < 2U || dci >= 32U)
		return EINVAL;

	/* Handles the ep condition. */
	ep = &d->endpoints[dci];
	if (ep->enabled)
		return 0;
	/* Dispatch the selected syntax or record type. */
	switch (drv_usb_endpoint_type(usbep)) {
	case DRV_USB_TRANSFER_ISOCHRONOUS:
		type = (desc->address & 0x80U) ? 5U : 1U;
		break;
	case DRV_USB_TRANSFER_BULK:
		type = (desc->address & 0x80U) ? 6U : 2U;
		break;
	case DRV_USB_TRANSFER_INTERRUPT:
		type = (desc->address & 0x80U) ? 7U : 3U;
		break;
	default:
		type = 4U;
		break;
	}

	/* Checks the drv xhci endpoint context encode result. */
	companion = drv_usb_endpoint_superspeed_companion(usbep);
	if (!drv_xhci_endpoint_context_encode(drv_usb_device_speed(d->usb),
					      type, desc->maximum_packet_size,
					      desc->interval, companion,
					      &endpoint_context)) {
		/* Failed. */
		return EINVAL;
	}

	/*
	 * A bulk or interrupt endpoint's Transaction Errors are retried by the
	 * worker; one that cannot start leaves the endpoint to halt for its
	 * class driver, so the failure is not an error here.
	 */
	if (type == 2U || type == 3U || type == 6U || type == 7U)
		(void)xhci_endpoint_worker_ensure(c);

	/* An isochronous endpoint's bookkeeping, published once it is configured. */
	isoch = NULL;
	if (type == 1U || type == 5U) {
		e = xhci_isoch_open(c, &isoch);
		if (e != 0)
			return e;
	}

	/* Handles the address availability. */
	if (ep->ring.dma.address == NULL) {
		/* Checks the ring alloc result. */
		e = ring_alloc(c, &ep->ring);
		if (e != 0) {
			kern_free(isoch);
			return e;
		}

		/* A ring of its own, freed again on a failure. */
		ring_allocated = 1;
	} else if (ep->dci != dci) {
		/* Failed. */
		kern_free(isoch);
		return EIO;
	}

	ep->dci = dci;
	input = d->input_context.address;
	kern_memset(input, 0, 4096U);
	control = (uint32_t *)input;
	control[1] = 1U | (1U << dci);
	entries = dci > d->context_entries ? dci : d->context_entries;
	fill_slot(c, d, input + c->context_size, entries);
	fill_endpoint(c, input + (dci + 1U) * c->context_size, ep,
		      &endpoint_context);

	/* Handles the e condition. */
	e = command(c, d->input_context.device_address, 0,
		    XHCI_TRB_TYPE(12) | XHCI_TRB_SLOT(d->slot), NULL);
	if (e) {
		/* Handles the ring allocated condition. */
		if (ring_allocated) {
			ring_free(c, &ep->ring);
			ep->dci = 0;
		}

		/* The bookkeeping goes too. */
		kern_free(isoch);

		/* Returns the computed result. */
		return e;
	}

	d->context_entries = entries;

	/* The bookkeeping starts with the ring (its producer is the ring's enqueue). */
	if (isoch != NULL) {
		isoch->producer = ep->ring.enqueue;
		isoch->consumer = ep->ring.enqueue;
		irq = spin_lock_irqsave(&c->active_lock);
		ep->isoch = isoch;
		spin_unlock_irqrestore(&c->active_lock, irq);
	}

	/* Starts with no retry owed and no error counted. */
	irq = spin_lock_irqsave(&c->active_lock);
	ep->retry_pending = 0;
	ep->transaction_errors = 0;
	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Enabled. */
	ep->enabled = 1;

	/* Succeeded. */
	return 0;
}
/* Core holds selection/control and has closed this interface's empty I/O gate. */
static int
xhci_streams_configure(struct drv_usb_hcd *h, struct drv_usb_endpoint *usbep,
    unsigned maximum_stream_id, unsigned *changed)
{
	struct xhci_controller *c;
	struct xhci_device *d;
	struct xhci_endpoint *ep;
	const struct drv_usb_endpoint_descriptor *desc;
	const struct drv_usb_superspeed_endpoint_companion_descriptor *companion;
	struct drv_xhci_endpoint_context_words encoded;
	uint64_t *contexts;
	uint8_t *input;
	uint32_t *control;
	unsigned dci, i, type;
	unsigned long irq;
	int error;

	*changed = 0;
	c = hcd_controller(h);
	if (maximum_stream_id != 3 || ((rd32(c->capability, 0x10U) >> 12) & 15U) == 0)
		return EOPNOTSUPP;
	error = xhci_submission_enter(c);
	if (error != 0)
		return error;
	d = xhci_usb_device(drv_usb_endpoint_device(usbep));
	desc = drv_usb_endpoint_descriptor(usbep);
	companion = drv_usb_endpoint_superspeed_companion(usbep);
	if (d == NULL || desc == NULL || companion == NULL ||
	    drv_usb_device_speed(d->usb) != DRV_USB_SPEED_SUPER ||
	    drv_usb_endpoint_type(usbep) != DRV_USB_TRANSFER_BULK ||
	    (companion->attributes & 31U) < 2 || (companion->attributes & 31U) > 16) {
		error = EINVAL;
		goto leave;
	}
	dci = (desc->address & 15U) * 2U + ((desc->address & 0x80U) != 0);
	if (dci < 2 || dci >= 32) {
		error = EINVAL;
		goto leave;
	}
	ep = &d->endpoints[dci];
	type = (desc->address & 0x80U) != 0 ? 6U : 2U;
	if (!drv_xhci_endpoint_context_encode(DRV_USB_SPEED_SUPER, type,
	    desc->maximum_packet_size, desc->interval, companion, &encoded)) {
		error = EINVAL;
		goto leave;
	}
	irq = spin_lock_irqsave(&c->active_lock);
	if (!ep->enabled || d->quiescing || c->controller_stopping || ep->active || ep->recovering) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		error = EBUSY;
		goto leave;
	}
	if (ep->maximum_stream_id != 0) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		error = ep->maximum_stream_id == maximum_stream_id ? 0 : EBUSY;
		goto leave;
	}
	ep->recovering = 1;
	c->endpoint_recoveries_busy++;
	spin_unlock_irqrestore(&c->active_lock, irq);

	error = drv_dma_alloc_coherent(h->dma, 64, 64, &ep->stream_contexts);
	if (error != 0)
		goto recover_leave;
	kern_memset(ep->stream_contexts.address, 0, 64);
	contexts = ep->stream_contexts.address;
	for (i = 0; i < 3; i++) {
		error = ring_alloc(c, &ep->streams[i]);
		if (error != 0) {
			xhci_streams_free(c, ep);
			goto recover_leave;
		}
		/* 16-byte entries, index zero invalid; primary transfer ring SCT=1. */
		contexts[(i + 1) * 2] = ep->streams[i].dma.device_address | 3U;
	}
	*changed = 1;
	error = xhci_endpoint_quiesce(c, d, dci);
	if (error != 0)
		goto recover_leave;
	ep->maximum_stream_id = maximum_stream_id;
	input = d->input_context.address;
	kern_memset(input, 0, 4096);
	control = (uint32_t *)input;
	control[0] = 1U << dci;
	control[1] = 1U | (1U << dci);
	fill_slot(c, d, input + c->context_size, d->context_entries);
	fill_endpoint(c, input + (dci + 1) * c->context_size, ep, &encoded);
	kern_io_write_barrier();
	error = command(c, d->input_context.device_address, 0,
	    XHCI_TRB_TYPE(12) | XHCI_TRB_SLOT(d->slot), NULL);
	/* Failure retains array/rings; core quarantines the device before reopening. */

recover_leave:
	irq = spin_lock_irqsave(&c->active_lock);
	xhci_recovery_leave_locked(c, ep);
	spin_unlock_irqrestore(&c->active_lock, irq);
leave:
	xhci_submission_leave(c);
	return error;
}

/* Takes one endpoint out of the device's configuration. */
static int
xhci_endpoint_disable(
	struct drv_usb_hcd *h,
	struct drv_usb_endpoint *usbep)
{
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d = xhci_usb_device(drv_usb_endpoint_device(usbep));
	struct xhci_endpoint *ep;
	struct drv_xhci_isoch *isoch;
	uint8_t *input;
	uint32_t *control;
	unsigned dci, entries;
	unsigned long irq;
	int busy;
	int error;

	/* Checks the current descriptor. */
	if (!d)
		return ENODEV;

	/* Handles the dci condition. */
	dci = (drv_usb_endpoint_address(usbep) & 15U) * 2U +
	      (drv_usb_endpoint_is_input(usbep) ? 1U : 0U);
	if (dci < 2U || dci >= 32U)
		return EINVAL;

	/* Checks the current descriptor. */
	if (!d->endpoints[dci].enabled)
		return 0;
	ep = &d->endpoints[dci];

	/* Handles the active availability (an isochronous endpoint only empty and idle). */
	irq = spin_lock_irqsave(&c->active_lock);
	busy = xhci_isoch_busy_locked(ep);
	if (ep->active != NULL || ep->recovering || d->quiescing || busy) {
		error = EBUSY;
		if (d->quiescing)
			error = ENODEV;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Failed. */
		return error;
	}

	/* Classifies the current input character. */
	if (c->endpoint_recoveries_busy == UINT_MAX)
		__builtin_trap();
	ep->recovering = 1U;
	c->endpoint_recoveries_busy++;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Process each element required by the operation. */
	for (entries = 31U; entries > 1U; entries--) {
		/* Handles the entries condition. */
		if (entries != dci && d->endpoints[entries].enabled)
			break;
	}

	input = d->input_context.address;
	kern_memset(input, 0, 4096U);
	control = (uint32_t *)input;
	control[0] = 1U << dci;
	control[1] = 1U;
	fill_slot(c, d, input + c->context_size, entries);
	error = command(c, d->input_context.device_address, 0,
			XHCI_TRB_TYPE(12) | XHCI_TRB_SLOT(d->slot), NULL);
	irq = spin_lock_irqsave(&c->active_lock);

	/* Checks the operation status. */
	if (error == 0) {
		ep->enabled = 0;
		ep->retry_pending = 0;
		ep->transaction_errors = 0;
	}
	xhci_recovery_leave_locked(c, ep);

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	d->context_entries = entries;
	xhci_streams_free(c, ep);

	/* An isochronous endpoint's bookkeeping goes with it. */
	irq = spin_lock_irqsave(&c->active_lock);
	isoch = ep->isoch;
	ep->isoch = NULL;
	spin_unlock_irqrestore(&c->active_lock, irq);
	kern_free(isoch);

	/* Succeeded. */
	return 0;
}

/*
 * event_lock is held across this ownership claim.  Therefore
 * cancellation, Disable Slot, and ring reuse cannot pass an event
 * which was dequeued but had not yet acquired its endpoint owner.
 */
static int
transfer_claim(
	struct xhci_controller *c,
	const struct xhci_trb *event)
{
	struct xhci_request *request;
	unsigned long irq;
	unsigned code = (event->status >> 24) & 0xffU;
	size_t residual = event->status & 0x00ffffffU;
	unsigned trb_offset;
	unsigned position;
	unsigned ignored;
	enum drv_xhci_normal_event event_kind;
	int payload_decides;
	int isochronous;
	int stopped;
	enum drv_xhci_error_action action;
	unsigned retries;
	unsigned told;
	unsigned slot;
	unsigned dci;

	/* An isochronous endpoint's event follows its own rules. */
	isochronous = xhci_isoch_event_locked(c, event);
	if (isochronous)
		return 1;

	irq = spin_lock_irqsave(&c->active_lock);

	/* Finds the queued request whose TD the event names. */
	request = xhci_event_request_locked(c, event, &trb_offset, &position);
	if (request == NULL) {
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Succeeded. */
		return 0;
	}

	/* A traced transfer notes when the controller reported it. */
	drv_usb_urb_trace_event(request->urb);

	/*
	 * During a suspend, a request that Stop Endpoint stopped stays on its
	 * ring: the resume rings the endpoint and the controller runs it on
	 * from where it stopped.  That includes a TD stopped after a short
	 * packet (Stopped - Short Packet).
	 */
	stopped = drv_xhci_completion_stopped(code);
	if (c->suspend_state != XHCI_SUSPEND_NONE && stopped) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		return 0;
	}

	/* Handles the request condition. */
	if (request->cancelling) {
		request->transfer_seen = 1U;
		request->completion_code = code;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/*
		 * Stop Endpoint normally ends an idle interrupt read this way.
		 * Keep other completions visible for timeout/completion races,
		 * without logging every quiet hub polling interval.
		 */
		if (code != XHCI_COMPLETION_STOPPED &&
		    code != XHCI_COMPLETION_STOPPED_LENGTH) {
			kern_logf("xhci: cancelled request slot=%u endpoint=%u "
				  "completion=%u residual=%u\n",
				  request->slot,
				  request->dci,
				  code,
				  (unsigned)residual);
		}

		/* Reports operation failure. */
		return 1;
	}

	/*
	 * The controller runs an endpoint's TDs in order, so only the head
	 * finishes.  An event naming a TD behind it is left alone, and the
	 * first few are told: the head is kept until its own event or a cancel.
	 */
	if (position != 0) {
		ignored = c->queue_events_ignored;
		if (c->queue_events_ignored != UINT_MAX)
			c->queue_events_ignored++;
		spin_unlock_irqrestore(&c->active_lock, irq);
		if (ignored < 8U) {
			kern_logf("xhci: event for queued TD %u behind the head "
				  "slot=%u endpoint=%u completion=%u ignored\n",
				  position,
				  request->slot,
				  request->dci,
				  code);
		}

		/* Not claimed. */
		return 0;
	}

	/*
	 * A Transaction Error halts a bulk or interrupt endpoint.  Most are
	 * short disturbances, so the worker resets the endpoint with the
	 * transfer state preserved and the same TD runs again, out of the
	 * class driver's sight.  Anything else that halts the endpoint, and a
	 * Transaction Error that was already run again too often, goes on and
	 * halts the endpoint for the class driver.
	 */
	action = xhci_transfer_error_locked(c, request, code, &retries);
	if (action == DRV_XHCI_ERROR_SOFT_RETRY) {
		told = c->retries_told;
		if (c->retries_told != UINT_MAX)
			c->retries_told++;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Tells the first few retries of a controller. */
		if (told < XHCI_RETRY_TELL_MAX) {
			kern_logf("xhci: slot %u endpoint %u transaction error; "
				  "retried (%u in a row)\n",
				  request->slot,
				  request->dci,
				  retries + 1U);
		}

		/* Claimed: the head stays until the worker has run it again. */
		return 1;
	}

	/*
	 * The payload TD of a request that ends with a zero-length TD has
	 * ended without halting the endpoint, so the zero-length TD runs next:
	 * the request waits for that TD's event and keeps what the payload
	 * reported.
	 */
	event_kind = drv_xhci_normal_event_kind(
		request->zero_packet != 0,
		trb_offset,
		request->trb_count,
		code);
	if (event_kind == DRV_XHCI_NORMAL_EVENT_WAIT_ZERO) {
		request->payload_seen = 1U;
		request->payload_code = code;
		request->payload_residual = residual;
		request->payload_trb_offset = trb_offset;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Claimed: the request stays at the head. */
		return 1;
	}

	/*
	 * The zero-length TD's event ends the request with what its payload
	 * TD reported, when the payload did not succeed.
	 */
	payload_decides = drv_xhci_normal_payload_decides(
		request->payload_seen != 0,
		request->payload_code);
	if (payload_decides) {
		code = request->payload_code;
		residual = request->payload_residual;
		trb_offset = request->payload_trb_offset;
	}

	/* Ends the request with what the event reported. */
	xhci_request_finish_locked(c, request, code, residual, trb_offset);

	slot = request->slot;
	dci = request->dci;
	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Tells every endpoint the class driver has to clear after a bus error. */
	if (action == DRV_XHCI_ERROR_HALT && code != DRV_XHCI_COMPLETION_STALL) {
		kern_logf("xhci: slot %u endpoint %u halted (completion %u, "
			  "%u retries); the driver clears it\n",
			  slot,
			  dci,
			  code,
			  retries);
	}

	/* Claimed: the request is finished or waits for its next event. */
	return 1;
}

/*
 * Decides what the head request's event means for a bulk or interrupt
 * endpoint and counts it.  Returns SOFT_RETRY after it marked the endpoint
 * to be retried and told the worker; HALT when the endpoint stays halted
 * for the class driver; NONE otherwise.  *retries is how many retries in a
 * row the endpoint had before this event.  Called under active_lock.
 */
static enum drv_xhci_error_action
xhci_transfer_error_locked(
	struct xhci_controller *c,
	struct xhci_request *request,
	unsigned code,
	unsigned *retries)
{
	struct drv_xhci_error_input input;
	struct xhci_endpoint *endpoint;
	struct xhci_device *device;
	enum drv_usb_transfer_type type;
	enum drv_xhci_error_action action;
	unsigned state;

	/* Nothing counted yet. */
	*retries = 0;
	endpoint = request->endpoint;
	device = request->device;

	/* Only a bulk or interrupt endpoint is retried or halted this way. */
	if (drv_usb_urb_control_request(request->urb) != NULL)
		return DRV_XHCI_ERROR_NONE;
	type = drv_usb_endpoint_type(drv_usb_urb_endpoint(request->urb));
	if (type != DRV_USB_TRANSFER_BULK &&
	    type != DRV_USB_TRANSFER_INTERRUPT) {
		return DRV_XHCI_ERROR_NONE;
	}

	/* A transfer that succeeded breaks the series of errors. */
	if (code == 1U || code == 13U) {
		endpoint->transaction_errors = 0;
		return DRV_XHCI_ERROR_NONE;
	}

	/* What the decision needs to know. */
	state = xhci_endpoint_state(c, device, request->dci);
	input.code = code;
	input.state = (enum drv_xhci_endpoint_state)state;
	input.bulk_or_interrupt = 1U;
	input.streams = endpoint->maximum_stream_id != 0 ? 1U : 0U;
	input.tt = device->tt_slot != 0 ? 1U : 0U;
	input.no_soft_retry = c->no_soft_retry;
	input.worker_ready = c->isoch_worker != NULL ? 1U : 0U;
	input.stopping = 0U;
	if (device->quiescing || c->controller_stopping || c->dma_quiesced)
		input.stopping = 1U;
	input.errors = endpoint->transaction_errors;

	/* Decides, and counts the series. */
	action = drv_xhci_error_action(&input);
	*retries = endpoint->transaction_errors;
	endpoint->transaction_errors = drv_xhci_errors_next(
		endpoint->transaction_errors,
		code,
		action);

	/* A retry is owed: the endpoint takes no transfer until the worker has run it. */
	if (action == DRV_XHCI_ERROR_SOFT_RETRY) {
		endpoint->retry_pending = 1U;
		__atomic_store_n(&c->isoch_pending, 1U, __ATOMIC_RELEASE);
	}

	/* Reports what is to be done. */
	return action;
}

/*
 * Ends the head request of an endpoint with the completion code and the
 * residual the controller reported for it, and puts it on the completion
 * list.  A control transfer that has only seen its short data stage stays
 * at the head instead.  Called under active_lock; the caller releases the
 * lock and runs the completions.
 *
 * A bulk or interrupt transfer whose code halts the endpoint raises the
 * endpoint's halt_publishing barrier.  Its end is then published through
 * drv_usb_hcd_complete_halted, so the USB core latches the halt first and
 * the class driver clears it with the device and the host controller reset
 * as a pair.
 */
static void
xhci_request_finish_locked(
	struct xhci_controller *c,
	struct xhci_request *request,
	unsigned code,
	size_t residual,
	unsigned trb_offset)
{
	const struct drv_usb_control_request *control_request;
	struct xhci_device *device;
	enum drv_usb_transfer_type type;
	size_t actual;
	unsigned state;
	int normal_short_valid;
	int halts;
	int unlinked;
	unsigned busy;

	/* Looks at what kind of transfer the request is and how much arrived. */
	device = request->device;
	control_request = drv_usb_urb_control_request(request->urb);
	actual = residual < request->length ? request->length - residual : 0;
	normal_short_valid = 1;

	/* Keeps a control transfer's short data stage and waits for its status. */
	if (control_request != NULL &&
	    drv_xhci_control_short_data_event(request->input, trb_offset,
					      request->trb_count, code)) {
		request->short_seen = 1U;
		request->short_actual = actual;

		/* The request stays at the head until its status stage ends. */
		return;
	}

	/* Measures what a short bulk or interrupt read really delivered. */
	if (control_request == NULL && request->input && code == 13U) {
		if (request->vector != NULL) {
			normal_short_valid = xhci_sg_short(request, trb_offset,
							   residual, &actual);
		} else {
			normal_short_valid = drv_xhci_normal_short_actual(
				request->bounce.device_address, request->length,
				trb_offset, residual, &actual);
		}
	}

	/* Takes what the control transfer's data stage delivered before its status. */
	if (request->short_seen)
		actual = request->short_actual;

	/* Chooses the status the class driver sees. */
	if (code == 1U) {
		request->terminal_status = DRV_USB_URB_COMPLETE;
	} else if (control_request == NULL && code == 13U &&
		   request->input && normal_short_valid) {
		request->terminal_status = DRV_USB_URB_COMPLETE;
	} else if (code == 6U) {
		request->terminal_status = DRV_USB_URB_STALL;
	} else {
		request->terminal_status = DRV_USB_URB_IO_ERROR;
	}

	/* Records what the controller reported for the completion path. */
	request->completion_code = code;
	request->completion_actual = actual;
	request->completion_residual = residual;
	request->completion_trb_offset = trb_offset;
	request->completion_next = NULL;

	/*
	 * Asks whether the error left the endpoint halted.  A halted endpoint
	 * runs no TD until Reset Endpoint, so the context's own state and the
	 * code both count; only a bulk or interrupt endpoint is recovered
	 * through the core's halt latch.
	 */
	halts = 0;
	if (control_request == NULL &&
	    request->terminal_status != DRV_USB_URB_COMPLETE) {
		state = xhci_endpoint_state(c, device, request->dci);
		halts = drv_xhci_queue_completion_halts(
			code,
			(enum drv_xhci_endpoint_state)state);
	}

	/* Chooses whether the end is published as a halt. */
	type = drv_usb_endpoint_type(drv_usb_urb_endpoint(request->urb));
	if (halts &&
	    type != DRV_USB_TRANSFER_BULK &&
	    type != DRV_USB_TRANSFER_INTERRUPT) {
		halts = 0;
	}

	/*
	 * Keeps HCD admission closed until the end is published to the USB
	 * core, which latches the halt first.  Once the active request is
	 * unlinked, this marker is the only HCD-side barrier against a
	 * same-endpoint TD slipping into the completion-publication window.
	 * A submit may already hold a queued endpoint while it builds a TD; it
	 * finds the endpoint halted and gives up.  The recovery hold keeps
	 * the endpoint's reset out until the publication is done.
	 */
	if (halts) {
		if (request->endpoint->halt_publishing ||
		    request->endpoint->recovering == UINT_MAX ||
		    c->endpoint_recoveries_busy == UINT_MAX)
			__builtin_trap();
		request->endpoint->recovering++;
		request->endpoint->halt_publishing = 1U;
		c->endpoint_recoveries_busy++;
		request->halt_publication = 1U;
	}

	/* Counts the completion that is now in flight. */
	busy = atomic_raw_fetch_add_relaxed(&c->completion_busy, 1U);
	if (busy == UINT_MAX)
		__builtin_trap();

	/* Takes the request off its endpoint and counts it against the device. */
	if (device->completions_busy == UINT_MAX)
		__builtin_trap();
	unlinked = xhci_request_unlink_locked(c, request);
	if (!unlinked)
		__builtin_trap();
	device->completions_busy++;

	/* Queues the request behind the completions already waiting. */
	if (c->completion_tail != NULL)
		c->completion_tail->completion_next = request;
	else
		c->completion_head = request;
	c->completion_tail = request;

	/*
	 * A halted endpoint runs no TD until Reset Endpoint, whose Set TR
	 * Dequeue then skips the TDs behind it, so they are retired behind
	 * the head now rather than left waiting for events that never come.
	 */
	if (halts && request->endpoint->active != NULL)
		xhci_queue_abort_locked(c, request->endpoint, DRV_USB_URB_IO_ERROR);
}

/*
 * Reports the error a submit to a bulk or interrupt endpoint is refused
 * with: EPIPE for a halted endpoint (the class driver clears it), EBUSY
 * while a retry waits, EIO for an endpoint that is not Running, and 0 when
 * the submit may go on.
 */
static int
xhci_submit_refusal_error(
	enum drv_xhci_submit_refusal refusal)
{
	/* Choose by the reason the submit is refused. */
	switch (refusal) {
	case DRV_XHCI_SUBMIT_GO:
		/* Succeeded: nothing refuses the submit. */
		return 0;
	case DRV_XHCI_SUBMIT_HALTED:
		/* The class driver recovers a halted endpoint with clear_halt. */
		return EPIPE;
	case DRV_XHCI_SUBMIT_BUSY:
		/* A retry owns the ring for the moment. */
		return EBUSY;
	case DRV_XHCI_SUBMIT_NOT_RUNNING:
	default:
		/* The endpoint is stopped for a reason the class driver cannot clear. */
		return EIO;
	}
}

/*
 * Retires every request still queued on an endpoint without an event of
 * its own, in queue order, onto the completion list behind those already
 * there, ending each with terminal.  The caller has made sure the
 * controller no longer runs them (a halted endpoint, or Stop Endpoint and
 * Set TR Dequeue).  Called under active_lock.
 */
static void
xhci_queue_abort_locked(
	struct xhci_controller *c,
	struct xhci_endpoint *endpoint,
	enum drv_usb_urb_status terminal)
{
	struct xhci_request *request;
	struct xhci_device *device;
	unsigned busy;
	int unlinked;

	/* Takes the head again and again until the queue is empty. */
	for (;;) {
		request = endpoint->active;
		if (request == NULL)
			break;
		device = request->device;

		/* Each one counts as a completion in flight, like one from an event. */
		if (device->completions_busy == UINT_MAX)
			__builtin_trap();
		busy = atomic_raw_fetch_add_relaxed(&c->completion_busy, 1U);
		if (busy == UINT_MAX)
			__builtin_trap();
		unlinked = xhci_request_unlink_locked(c, request);
		if (!unlinked)
			__builtin_trap();
		device->completions_busy++;

		/* Ends it without data and without a logged error of its own. */
		request->aborted = 1U;
		request->terminal_status = terminal;
		request->completion_actual = 0;
		request->completion_residual = request->length;
		request->completion_next = NULL;

		/* Queues it behind the completions already waiting. */
		if (c->completion_tail != NULL)
			c->completion_tail->completion_next = request;
		else
			c->completion_head = request;
		c->completion_tail = request;
	}
}

/* Marks every request queued on an endpoint with a cancel's state (1 running, 2 failed). */
static void
xhci_queue_mark_cancelling_locked(
	struct xhci_endpoint *endpoint,
	unsigned cancelling)
{
	struct xhci_request *request;
	unsigned position;

	/* A cancel ends the request, so a retry still owed for it is dropped. */
	if (cancelling != 0)
		endpoint->retry_pending = 0;

	/* Marks each queued request. */
	for (position = 0; position < endpoint->queue.count; position++) {
		request = drv_xhci_queue_at(&endpoint->queue, position);
		request->cancelling = cancelling;
	}
}

/*
 * Returns how many requests an URB's endpoint may have queued: what its
 * class driver asked for (drv_usb_endpoint_queue_depth) for a bulk
 * endpoint without streams, one for any other.
 */
static unsigned
xhci_queue_depth(
	const struct xhci_endpoint *endpoint,
	struct drv_usb_urb *urb)
{
	const struct drv_usb_control_request *control;
	struct drv_usb_endpoint *usb_endpoint;
	enum drv_usb_transfer_type type;
	unsigned depth;

	/* A control transfer and an endpoint with streams keep one request. */
	control = drv_usb_urb_control_request(urb);
	if (control != NULL)
		return 1;
	if (endpoint->maximum_stream_id != 0)
		return 1;

	/* Only a bulk endpoint queues more. */
	usb_endpoint = drv_usb_urb_endpoint(urb);
	type = drv_usb_endpoint_type(usb_endpoint);
	if (type != DRV_USB_TRANSFER_BULK)
		return 1;

	/* What the class driver asked for, within the queue's capacity. */
	depth = drv_usb_endpoint_queue_depth(usb_endpoint);
	if (depth == 0)
		depth = 1;
	if (depth > DRV_XHCI_QUEUE_MAX)
		depth = DRV_XHCI_QUEUE_MAX;

	/* Succeeded. */
	return depth;
}

/* Completes one request and hands it back to its caller. */
static void
xhci_completion_finish(
	struct xhci_controller *c,
	struct xhci_request *request)
{
	struct xhci_device *device = request->device;
	struct drv_usb_urb *urb = request->urb;
	const struct drv_usb_control_request *control_request =
		drv_usb_urb_control_request(urb);
	enum drv_usb_urb_status terminal_status = request->terminal_status;
	struct xhci_endpoint *halt_endpoint =
		request->halt_publication ? request->endpoint : NULL;
	size_t completion_actual = request->completion_actual;
	unsigned long irq;

	/* Logs a transfer that ended in error, but not one retired behind another or with a cancel. */
	if (!request->aborted &&
	    (request->terminal_status != DRV_USB_URB_COMPLETE ||
	     (request->completion_residual != 0 &&
	      request->completion_code != 13U))) {
		/* Handles the control request availability. */
		if (control_request != NULL) {
			kern_logf(
				"xhci: control port=%u slot=%u request=%02x "
				"type=%02x value=%04x index=%04x stage=%u "
				"completion=%u residual=%u length=%u "
				"state=%u\n",
				request->port, request->slot,
				control_request->request,
				control_request->request_type,
				control_request->value, control_request->index,
				request->completion_trb_offset,
				request->completion_code,
				(unsigned)request->completion_residual,
				(unsigned)request->length,
				xhci_endpoint_state(c, device, request->dci));
		} else {
			kern_logf("xhci: transfer completion=%u residual=%u "
				   "length=%u slot=%u endpoint=%u port=%u "
				   "direction=%s\n",
				   request->completion_code,
				   (unsigned)request->completion_residual,
				   (unsigned)request->length, request->slot,
				   request->dci, request->port,
				   request->input ? "in" : "out");
		}
	}

	/* Checks the drv usb urb buffer result. */
	if (request->terminal_status == DRV_USB_URB_COMPLETE &&
	    request->input && request->completion_actual != 0 &&
	    drv_usb_urb_buffer(urb) != request->staging) {
		kern_memcpy(drv_usb_urb_buffer(urb), request->staging,
		       request->completion_actual);
		io_stats_record(IO_XHCI_BOUNCE_COPY,
				request->completion_actual);
	}

	drv_usb_urb_set_hcd_data(urb, NULL);

	/*
	 * Return request/DMA ownership before terminal publication, allowing a
	 * callback to submit a different URB immediately.  The completed URB
	 * stays HCD-owned until its own callback returns.
	 */
	xhci_request_release(c, request);
	if (halt_endpoint != NULL) {
		/* The endpoint halted: the core latches it before publishing the end. */
		drv_usb_hcd_complete_halted(&c->hcd, urb, terminal_status,
					    completion_actual);
	} else {
		drv_usb_hcd_complete(&c->hcd, urb, terminal_status,
				     completion_actual);
	}

	irq = spin_lock_irqsave(&c->active_lock);

	/*
	 * transfer_claim incremented this device's completions_busy before
	 * unlink; xhci_device_quiesce cannot release the endpoint graph until
	 * the marker is cleared and that checked owner is dropped below.
	 */
	if (halt_endpoint != NULL) {
		/* Handles the stall endpoint condition. */
		if (!halt_endpoint->halt_publishing)
			__builtin_trap();
		halt_endpoint->halt_publishing = 0U;
		xhci_recovery_leave_locked(c, halt_endpoint);
	}

	/* Handles the device condition. */
	if (device->completions_busy == 0)
		__builtin_trap();
	device->completions_busy--;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Checks the atomic raw fetch add release result. */
	if (atomic_raw_fetch_add_release(&c->completion_busy, (unsigned)-1) ==
	    0)
		__builtin_trap();
}

/* Completes every request that is ready to be handed back. */
static void
xhci_completion_drain(
	struct xhci_controller *c)
{
	struct xhci_request *request;
	unsigned long irq;

	/* Classifies the current input character. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (c->completion_dispatch_busy) {
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Returns the computed result. */
		return;
	}

	c->completion_dispatch_busy = 1U;
	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Handles the request availability. */
		request = c->completion_head;
		if (request == NULL) {
			c->completion_tail = NULL;
			c->completion_dispatch_busy = 0;
			spin_unlock_irqrestore(&c->active_lock, irq);

			/* Returns the computed result. */
			return;
		}

		c->completion_head = request->completion_next;

		/* Handles the completion head availability. */
		if (c->completion_head == NULL)
			c->completion_tail = NULL;
		request->completion_next = NULL;
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_completion_finish(c, request);
		irq = spin_lock_irqsave(&c->active_lock);
	}
}

/* Stops interrupt production after a fatal controller status, retaining DMA. */
static void
xhci_irq_fail(
	struct xhci_controller *c,
	uint32_t status)
{
	uint32_t command;
	uint16_t pci_command;
	uint16_t readback;
	unsigned long irq;
	int mask_error;

	/* Serializes the fault with polling event consumers on other CPUs. */
	event_lock(c);

	__atomic_store_n(&c->irq_fault_status, status, __ATOMIC_RELEASE);

	event_unlock(c);

	/* Prevents fresh USB operations or transfers from joining this controller. */
	irq = spin_lock_irqsave(&c->active_lock);

	c->controller_stopping = 1U;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* An inaccessible BAR must not be used to acknowledge or drain event data. */
	if (status != UINT32_MAX) {
		/* Disables the local interrupter without changing a shared GIC line. */
		event_lock(c);

		c->interrupter_enabled = 0U;
		xhci_interrupter_write_locked(c, 1U);

		event_unlock(c);

		/* Requests a stop without waiting in IRQ or claiming DMA quiescence. */
		command = rd32(c->operational, XHCI_USBCMD);
		command &= ~(XHCI_CMD_RUN | XHCI_CMD_INTE);
		wr32(c->operational, XHCI_USBCMD, command);
		(void)rd32(c->operational, XHCI_USBSTS);
	}

	/* Contains this PCI function's level pin without masking other users. */
	pci_command = 0U;
	readback = 0U;
	mask_error = drv_pci_device_config_read16(
	    c->pci,
	    XHCI_PCI_COMMAND,
	    &pci_command);
	if (mask_error == 0) {
		mask_error = drv_pci_device_config_write16(
		    c->pci,
		    XHCI_PCI_COMMAND,
		    (uint16_t)(pci_command | XHCI_PCI_COMMAND_INTX_DISABLE));
		if (mask_error == 0) {
			mask_error = drv_pci_device_config_read16(
			    c->pci,
			    XHCI_PCI_COMMAND,
			    &readback);
			if (mask_error == 0 &&
			    (readback & XHCI_PCI_COMMAND_INTX_DISABLE) == 0U)
				mask_error = EIO;
		}
	}

	/* Reports one fault; the sticky status prevents hot-loop repetition. */
	kern_logf("xhci: controller IRQ fault USBSTS=%08x INTx mask=%d; "
		  "retaining DMA\n",
		  status,
		  mask_error);
}

/* Serves one bounded event batch and completes its interrupt acknowledgement. */
static int
xhci_irq(
	void *argument)
{
	struct xhci_controller *c;
	struct xhci_trb event;
	uint64_t pointer;
	uint32_t status;
	uint32_t fault_status;
	unsigned type;
	unsigned suspend_state;
	unsigned count;
	unsigned busy;
	int available;
	int handled;
	int matches;

	/* Keeps teardown from retiring the controller during this callback. */
	c = argument;
	handled = 0;
	io_stats_record(IO_XHCI_IRQ_ENTRY, 0);
	busy = atomic_raw_fetch_add_relaxed(&c->irq_busy, 1U);
	if (busy == UINT_MAX)
		__builtin_trap();

	if (c->is_dwc3 && c->mapping.address != NULL) {
		uint32_t evntcnt = rd32(c->mapping.address, DWC3_GEVNTCNT0);
		if (evntcnt > 0) {
			wr32(c->mapping.address, DWC3_GEVNTCNT0, evntcnt);
			handled = 1;
		}
	}

	/* A halted or faulted controller cannot provide valid event DMA. */
	suspend_state = __atomic_load_n(&c->suspend_state, __ATOMIC_ACQUIRE);
	fault_status = __atomic_load_n(&c->irq_fault_status, __ATOMIC_ACQUIRE);
	if (suspend_state != XHCI_SUSPEND_HALTED && fault_status == 0U &&
	    c->operational != NULL) {
		/* Tests fatal status before trusting any producer-owned descriptor. */
		status = rd32(c->operational, XHCI_USBSTS);
		if (status == UINT32_MAX ||
		    (status & (XHCI_STS_HCE | XHCI_STS_FATAL)) != 0U) {
			xhci_irq_fail(c, status);
			handled = 1;
		} else if ((status & XHCI_STS_EINT) != 0U) {
			/* Acknowledges only EINT, preserving unrelated W1C status. */
			io_stats_record(IO_XHCI_IRQ_OWNED, 0);
			handled = 1;
			wr32(c->operational, XHCI_USBSTS, XHCI_STS_EINT);

			/* Completes posted IMAN.IP acknowledgement before consuming the batch. */
			event_lock(c);

			xhci_interrupter_write_locked(c, 1U);

			event_unlock(c);

			/* Limits hard IRQ work to one ring so timer and command owner can resume. */
			for (count = 0; count < XHCI_RING_TRBS; count++) {
				/* Copies and claims one event against the competing command consumer. */
				event_lock(c);

				available = event_take(c, &event);

				/* Classifies only descriptors published by the producer. */
				type = 0U;
				if (available)
					type = (event.control >> 10) & 0x3fU;

				/* Claims transfer ownership before another consumer can advance. */
				if (available && type == 32U)
					(void)transfer_claim(c, &event);

				event_unlock(c);

				/* Even an empty/spurious interrupt must end EHB below. */
				if (!available)
					break;
				io_stats_record(IO_XHCI_IRQ_EVENT, 0);
				handled = 1;

				/* Hands matching command events to their waiting ring owner. */
				if (type == 33U) {
					pointer = xhci_event_pointer(&event);
					event_lock(c);

					busy = __atomic_load_n(
					    &c->command_busy,
					    __ATOMIC_ACQUIRE);
					matches =
					    drv_xhci_command_completion_matches(
						c->command_address,
						pointer);
					if (busy != 0U &&
					    matches &&
					    !c->command_event_ready) {
						c->command_event = event;
						c->command_event_ready = 1U;
					}

					event_unlock(c);
				} else if (type == 34U) {
					/* Wakes enumeration outside hard IRQ context. */
					port_change_defer(c);
				}
			}

			/* Ends the batch even when no descriptor matched the current cycle. */
			event_lock(c);

			xhci_event_dequeue_publish_locked(c, 1U);

			event_unlock(c);

			/* Isochronous callbacks only wake, so they go even while a command holds the ring. */
			xhci_isoch_drain(c);
			xhci_isoch_kick(c);

			/* Defers command-recursive callbacks until the waiting gate is released. */
			busy =
			    __atomic_load_n(&c->command_busy, __ATOMIC_ACQUIRE);
			if (busy == 0U)
				xhci_completion_drain(c);
		} else if (c->runtime != NULL && (rd32(c->runtime, 0x20U) & 1U) != 0U) {
			event_lock(c);
			xhci_interrupter_write_locked(c, 1U);
			event_unlock(c);
			handled = 1;
		}
	}

	/* Publishes that IRQ no longer owns the controller or its DMA. */
	busy = atomic_raw_fetch_add_release(&c->irq_busy, (unsigned)-1);
	if (busy == 0U)
		__builtin_trap();

	/* Succeeded: reports whether this callback consumed a controller cause. */
	return handled;
}

/*
 * Serves root port changes outside interrupt context.
 *
 * The worker scans the root ports when a Port Status Change Event, a resume
 * or the first probe wakes it, and otherwise sleeps without a deadline.  Two
 * cases leave work that no event will announce, and only they give the sleep
 * a deadline: a device whose teardown a driver still holds, and a change bit
 * set between the scan's read of a port and its clearing of the bits it saw
 * (the controller generates the event only when the port's change bits go
 * from all clear to one set, so that bit would raise none).
 */
static void
xhci_port_worker(
	void *argument)
{
	struct xhci_controller *c = argument;
	unsigned rescans, stopping, ready;
	uint64_t deadline;
	int retained, left;

	rescans = 0;

	/* Scans the ports once for every wake, until the stop. */
	for (;;) {
		/* Leaves at the stop, before taking the next change. */
		stopping = __atomic_load_n(&c->port_stopping, __ATOMIC_ACQUIRE);
		if (stopping != 0U)
			return;

		/* Takes the published changes: one scan sees them all. */
		(void)__atomic_exchange_n(&c->port_pending, 0U, __ATOMIC_ACQ_REL);

		/* Scans the ports, then looks for what the scan left. */
		retained = 0;
		left = 0;
		ready = __atomic_load_n(&c->root_ready, __ATOMIC_ACQUIRE);
		if (ready != 0U) {
			retained = drv_usb_hcd_root_hub_changed(&c->hcd);
			xhci_port_warm_recover(c);
			left = xhci_port_changes_left(c);
		}

		/* Leaves at a stop that came during the scan. */
		stopping = __atomic_load_n(&c->port_stopping, __ATOMIC_ACQUIRE);
		if (stopping != 0U)
			return;

		/* A change bit left set is a change: scanned again at once, a few times. */
		if (left && rescans < XHCI_ROOT_RESCANS) {
			rescans++;
			continue;
		}
		rescans = 0;

		/* Work no event will announce gets a deadline; otherwise there is none. */
		deadline = 0;
		if (retained || left)
			deadline = clock_ticks() +
				   kern_ms_to_ticks(XHCI_ROOT_RETRY_MS);

		/* Sleeps until the next change, the stop or the deadline. */
		xhci_port_wait(c, deadline);
	}
}

/*
 * Reports whether the controller holds a device slot on a root port: the USB
 * core owns that device and resets the port itself.  Called under active_lock.
 */
static int
xhci_port_has_slot_locked(
	struct xhci_controller *c,
	unsigned port)
{
	struct xhci_device *device;

	/* Each device the controller knows. */
	for (device = c->devices; device != NULL; device = device->next) {
		/* A slot that is gone does not hold the port. */
		if (device->slot == 0U || device->slot_disabled)
			continue;
		if (device->root_port == port + 1U)
			return 1;
	}
	return 0;
}

/*
 * Gives a USB 3 root port a warm reset of its own when its link is Inactive,
 * in Compliance or cold attached, whatever its connection status says.  Such
 * a link may read as not connected, and then the USB core takes the device
 * away and never resets the port; only a warm reset trains it again, and the
 * connection change that follows lets the core enumerate the port.  A port
 * that holds a device slot is left to the core, which resets it keeping the
 * device.  A port gets one warm reset for one trouble, and a few in a window
 * of time: after that it is left alone until it reports a real connection
 * change.  The worker calls this after the scan, so that the core's own
 * reset of a connected port is not interrupted.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/core/hub.c
 * (hub_port_warm_reset_required, port_event): a SuperSpeed port whose link
 * is Inactive or in Compliance is given a warm reset.
 */
static void
xhci_port_warm_recover(
	struct xhci_controller *c)
{
	uint8_t issued[32];
	uint8_t gave_up[32];
	enum drv_xhci_warm_action action;
	enum drv_xhci_warm_verdict verdict;
	unsigned long irq;
	unsigned marked;
	unsigned port;
	uint32_t portsc;
	uint32_t status[256];
	uint64_t now_ms;

	kern_memset(issued, 0, sizeof(issued));
	kern_memset(gave_up, 0, sizeof(gave_up));
	now_ms = kern_ticks_to_ms(clock_ticks());
	irq = spin_lock_irqsave(&c->active_lock);

	/* The registers are read only while the controller runs. */
	if (c->suspend_state != XHCI_SUSPEND_NONE ||
	    c->controller_stopping || c->dma_quiesced) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		return;
	}

	/* Looks at every root port. */
	for (port = 0; port < c->ports && port < 256U; port++) {
		portsc = rd32(c->operational, XHCI_PORTSC(port));
		marked = (c->warm_marked_ports[port / 8U] >> (port % 8U)) & 1U;
		action = drv_xhci_port_warm_action(portsc, marked,
		    (unsigned)xhci_port_has_slot_locked(c, port));

		/* A port that came back, or is plainly empty, ends its mark. */
		if (action == DRV_XHCI_WARM_CLEAR)
			c->warm_marked_ports[port / 8U] &= (uint8_t)~(1U << (port % 8U));
		if (action != DRV_XHCI_WARM_ISSUE)
			continue;

		/* A port whose link keeps failing is given up until it is plugged again. */
		verdict = drv_xhci_warm_window_request(&c->warm_windows[port], now_ms);
		if (verdict == DRV_XHCI_WARM_GIVE_UP)
			gave_up[port / 8U] |= (uint8_t)(1U << (port % 8U));
		if (verdict != DRV_XHCI_WARM_GO)
			continue;

		/* A port whose link will not train gets its warm reset, once for this trouble. */
		wr32(c->operational, XHCI_PORTSC(port),
		     drv_xhci_port_warm_reset_value(portsc));
		c->warm_marked_ports[port / 8U] |= (uint8_t)(1U << (port % 8U));
		issued[port / 8U] |= (uint8_t)(1U << (port % 8U));
		status[port] = portsc;
	}
	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Tells what was done, outside the lock. */
	for (port = 0; port < c->ports && port < 256U; port++) {
		if ((issued[port / 8U] & (1U << (port % 8U))) != 0)
			kern_logf("xhci: port %u link did not train (portsc %08x); giving it a warm reset\n",
				   port + 1U, status[port]);
		if ((gave_up[port / 8U] & (1U << (port % 8U))) != 0)
			kern_logf("xhci: port %u link still does not train; giving up until it is plugged again\n",
				   port + 1U);
	}
}

/*
 * Reports whether a root port has a change bit set, or a change a reset after
 * the sleep reports, that no scan has taken yet.
 */
static int
xhci_port_changes_left(
	struct xhci_controller *c)
{
	unsigned long irq;
	unsigned port;
	uint32_t status;
	int forced, left;

	left = 0;
	irq = spin_lock_irqsave(&c->active_lock);

	/*
	 * The registers are read only while the controller runs.  A suspend
	 * takes the ports over and its resume wakes the worker, so nothing is
	 * left then; this never waits for the suspend, which waits for the
	 * worker.
	 */
	if (c->suspend_state == XHCI_SUSPEND_NONE &&
	    !c->controller_stopping && !c->dma_quiesced) {
		/* Looks at every root port until one has a change. */
		for (port = 0; port < c->ports && !left; port++) {
			/* Reads the port's status and its forced change. */
			status = rd32(c->operational, XHCI_PORTSC(port));
			forced = xhci_port_forced(c, port);

			/* Either one is a change no scan has taken. */
			if ((status & XHCI_PORT_CHANGE) != 0 || forced)
				left = 1;
		}
	}

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Reports whether a change is left. */
	return left;
}

/*
 * Sleeps the port worker until a port change or a stop is published, or until
 * the deadline (0 is none).
 */
static void
xhci_port_wait(
	struct xhci_controller *c,
	uint64_t deadline)
{
	unsigned long irq;
	uint64_t observed;
	unsigned pending, stopping;
	int error;

	irq = spin_lock_irqsave(&c->port_lock);

	/* Sleeps while nothing is published; the waker publishes under this lock. */
	for (;;) {
		/* Ends the wait at a published change or stop. */
		pending = __atomic_load_n(&c->port_pending, __ATOMIC_ACQUIRE);
		stopping = __atomic_load_n(&c->port_stopping, __ATOMIC_ACQUIRE);
		if (pending != 0U || stopping != 0U)
			break;

		/* Sleeps past no wake: one after the sequence was read refuses the sleep. */
		observed = waitq_sequence(&c->port_waitq);
		error = waitq_sleep(&c->port_waitq, &c->port_lock, observed,
				    deadline, 0);

		/* Ends the wait at the deadline. */
		if (error == ETIMEDOUT)
			break;
	}

	spin_unlock_irqrestore(&c->port_lock, irq);
}

/* Publishes a port change, or the stop, and wakes the port worker. */
static void
xhci_port_wake(
	struct xhci_controller *c,
	int stop)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&c->port_lock);

	/* The flag the worker reads, then the wake of a worker asleep on it. */
	if (stop)
		__atomic_store_n(&c->port_stopping, 1U, __ATOMIC_RELEASE);
	else
		__atomic_store_n(&c->port_pending, 1U, __ATOMIC_RELEASE);
	waitq_wake_all(&c->port_waitq);

	spin_unlock_irqrestore(&c->port_lock, irq);
}

/* Starts the thread that serves root port changes. */
static int
xhci_worker_start(
	struct xhci_controller *c)
{
	struct thread *worker;
	int error;

	c->port_stopping = 0;
	c->port_pending = 0;

	/* Checks the operation status. */
	error = kthread_create(xhci_port_worker, c, SCHED_PRIORITY_DEFAULT,
			       &worker);
	if (error)
		return error;
	c->port_worker = worker;
	thread_start(worker);

	/* Succeeded. */
	return 0;
}

/* Stops that thread and waits for it. */
static void
xhci_worker_stop(
	struct xhci_controller *c)
{
	struct thread *worker = c->port_worker;

	/* Handles the worker condition. */
	if (!worker)
		return;
	c->port_worker = NULL;

	/* Wakes the worker so it sees the stop request. */
	xhci_port_wake(c, 1);

	/* Waits until the worker has ended. */
	kern_thread_wait_exit(worker);
	(void)thread_wait(worker, NULL);
}

/* Counts the descriptors one buffer needs, page by page. */
static unsigned
normal_trb_count(
	uint64_t address,
	size_t length)
{
	size_t chunk;
	unsigned count = 0;

	/* Checks the current data length. */
	if (length == 0)
		return 1;
	/* Process each remaining element. */
	while (length != 0) {
		/* Handles the chunk condition. */
		chunk = 0x10000U - (size_t)(address & 0xffffU);
		if (chunk > length)
			chunk = length;
		address += chunk;
		length -= chunk;
		count++;
	}

	/* Returns the computed result. */
	return count;
}

/* Appends the descriptors one data buffer needs to a ring. */
static uint64_t
enqueue_normal(
	struct xhci_ring *ring,
	uint64_t address,
	size_t length,
	int input,
	size_t maximum_packet_size,
	int zero_packet)
{
	struct drv_xhci_normal_words words;
	uint64_t final_trb;
	size_t total_length, cumulative, chunk;
	unsigned count;
	int last_trb;

	/* A transfer of no data is one zero-length TRB, its own TD. */
	if (length == 0) {
		final_trb = ring_push(ring, address, 0,
				      XHCI_TRB_TYPE(1) | XHCI_TRB_IOC);

		/* Succeeded: the TD's only TRB. */
		return final_trb;
	}

	/* Splits the payload at each 64 KiB boundary into one TD of chained TRBs. */
	count = normal_trb_count(address, length);
	total_length = length;
	cumulative = 0;
	final_trb = 0;
	while (length != 0) {
		chunk = 0x10000U - (size_t)(address & 0xffffU);
		if (chunk > length)
			chunk = length;
		count--;
		cumulative += chunk;
		last_trb = 0;
		if (count == 0)
			last_trb = 1;
		drv_xhci_normal_payload_words(
			chunk,
			total_length,
			cumulative,
			maximum_packet_size,
			input,
			last_trb,
			&words);
		final_trb = ring_push(ring, address, words.status,
				      words.control);
		address += chunk;
		length -= chunk;
	}

	/* The terminating zero-length packet is a TD of its own after the payload's. */
	if (zero_packet) {
		drv_xhci_normal_zero_words(&words);
		final_trb = ring_push(ring, 0, words.status, words.control);
	}

	/* Succeeded: the last TRB pushed. */
	return final_trb;
}

static int
xhci_endpoint_dequeue_all(struct xhci_controller *c, struct xhci_device *d,
    struct xhci_endpoint *endpoint, unsigned dci, unsigned *completion)
{
	struct xhci_ring *ring;
	uint64_t dequeue;
	unsigned stream;
	int error;

	stream = endpoint->maximum_stream_id != 0 ? 1 : 0;
	do {
		ring = xhci_stream_ring(endpoint, stream);
		if (ring == NULL || ring->dma.address == NULL)
			return EIO;
		dequeue = ring->dma.device_address + (uint64_t)ring->enqueue * sizeof(struct xhci_trb);
		dequeue |= ring->cycle ? 1U : 0U;
		if (stream != 0)
			dequeue |= 2U; /* Primary transfer ring SCT. */
		error = command_ex(c, dequeue, stream << 16,
		    XHCI_TRB_TYPE(16) | (dci << 16) | XHCI_TRB_SLOT(d->slot), NULL, completion);
		if (error != 0)
			return error;
		stream++;
	} while (stream <= endpoint->maximum_stream_id);
	return 0;
}

/* Restarts an endpoint whose ring has been emptied. */
static int
xhci_endpoint_restart_empty(
	struct xhci_controller *c,
	struct xhci_device *d,
	struct xhci_endpoint *endpoint,
	unsigned dci, unsigned stream)
{
	uint64_t deadline;
	unsigned state;

	/* Handles the address availability. */
	if (xhci_stream_ring(endpoint, stream) == NULL)
		return EIO;

	/*
	 * Set TR Dequeue points at the software producer, whose cycle bit
	 * denotes an empty ring.  Ring the endpoint and require hardware to
	 * publish Running before either recovery succeeds or cancelled DMA
	 * ownership is released.
	 */
	xhci_ring_doorbell(c, d->slot, dci | (stream << 16));
	deadline = clock_ticks() + kern_ms_to_ticks(XHCI_WAIT_MS);
	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Handles the state condition. */
		state = xhci_endpoint_state(c, d, dci);
		if (state == DRV_XHCI_ENDPOINT_RUNNING)
			return 0;
		if (state == DRV_XHCI_ENDPOINT_DISABLED ||
		    state == DRV_XHCI_ENDPOINT_HALTED ||
		    state == DRV_XHCI_ENDPOINT_ERROR) {
			/* Failed. */
			return EIO;
		}

		/* Classifies the current input character. */
		if (c->controller_stopping || c->dma_quiesced || d->quiescing)
			return ENODEV;

		/* Checks the sched ticks result. */
		if (clock_ticks() >= deadline)
			return ETIMEDOUT;
		kern_thread_yield();
	}
}

/* Brings a halted endpoint back into service. */
static int
xhci_endpoint_recover(
	struct xhci_controller *c,
	struct xhci_device *d,
	struct xhci_endpoint *endpoint,
	unsigned dci)
{
	enum drv_xhci_cancel_action action;
	enum drv_xhci_cancel_action previous_action =
		DRV_XHCI_CANCEL_QUIESCE_CONTROLLER;
	unsigned state = UINT32_MAX, previous_state = UINT32_MAX;
	unsigned attempt, completion = 0;
	int error = EIO;

	/* Process each element required by the operation. */
	for (attempt = 0; attempt < 8U; attempt++) {
		state = xhci_endpoint_state(c, d, dci);

		/* Handles the attempt condition. */
		action = drv_xhci_recovery_action(
			(enum drv_xhci_endpoint_state)state);
		if (attempt != 0 && state == previous_state &&
		    action == previous_action) {
			error = EIO;
			break;
		}

		previous_state = state;
		previous_action = action;
		completion = 0;
		/* Dispatch the selected operation case. */
		switch (action) {
		case DRV_XHCI_CANCEL_COMPLETE:
			/* Succeeded. */
			return 0;
		case DRV_XHCI_CANCEL_RESET_ENDPOINT:
			error = command_ex(c, 0, 0,
					   XHCI_TRB_TYPE(14) | (dci << 16) |
						   XHCI_TRB_SLOT(d->slot),
					   NULL, &completion);
			break;
		case DRV_XHCI_CANCEL_SET_TR_DEQUEUE:
			error = xhci_endpoint_dequeue_all(c, d, endpoint, dci, &completion);
			if (error == 0) {
				/* Checks the operation status. */
				error = xhci_endpoint_restart_empty(
					c, d, endpoint, dci, endpoint->maximum_stream_id != 0 ? 1U : 0U);
				if (error == 0)
					return 0;
			}

			break;
		case DRV_XHCI_CANCEL_STOP_ENDPOINT:
		case DRV_XHCI_CANCEL_QUIESCE_CONTROLLER:
		default:
			error = EIO;
			break;
		}

		/*
		 * Completion 19 can be a state-transition race.  Re-read the
		 * output context, but never repeat a command against an
		 * unchanged state/action pair.
		 */
		if (error != 0 && completion != 19U)
			break;
	}

	kern_logf("xhci: slot %u endpoint %u recovery failed (%d, "
		   "completion=%u, state=%u); new TD rejected\n",
		   d->slot, dci, error, completion, state);

	/* Returns the computed result. */
	return error != 0 ? error : EIO;
}

/* Clears an endpoint's halt and restarts its ring. */
static int
xhci_endpoint_reset(
	struct drv_usb_hcd *h,
	struct drv_usb_endpoint *usbep)
{
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d;
	struct xhci_endpoint *endpoint;
	enum drv_xhci_endpoint_reset_admission admission;
	uint64_t wait_started;
	unsigned dci;
	unsigned long irq;
	int busy;
	int error;

	/* Handles the usbep availability. */
	if (usbep == NULL)
		return EINVAL;

	/* Handles the d availability. */
	d = xhci_usb_device(drv_usb_endpoint_device(usbep));
	if (d == NULL)
		return ENODEV;

	/* Handles the dci condition. */
	dci = (drv_usb_endpoint_address(usbep) & 15U) * 2U +
	      (drv_usb_endpoint_is_input(usbep) ? 1U : 0U);
	if (dci < 2U || dci >= 32U)
		return EINVAL;
	endpoint = &d->endpoints[dci];

	/*
	 * An isochronous endpoint recovers only through its worker: the
	 * core's reset of a newly selected alternate's
	 * endpoints finds it empty and idle and has nothing to do; one with
	 * requests or an owner is busy.  A halt it may have is the worker's
	 * at the next enqueue (B-R3).
	 */
	if (endpoint->isoch != NULL) {
		irq = spin_lock_irqsave(&c->active_lock);
		busy = xhci_isoch_busy_locked(endpoint);
		spin_unlock_irqrestore(&c->active_lock, irq);
		if (busy)
			return EBUSY;
		return 0;
	}
	wait_started = clock_ticks();
	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		irq = spin_lock_irqsave(&c->active_lock);

		/* Handles the address availability. */
		if (!endpoint->enabled || endpoint->dci != dci ||
		    endpoint->ring.dma.address == NULL || d->quiescing ||
		    c->controller_stopping || c->dma_quiesced) {
			error = !endpoint->enabled || d->quiescing ||
						c->controller_stopping ||
						c->dma_quiesced
					? ENODEV
					: EIO;
			spin_unlock_irqrestore(&c->active_lock, irq);

			/* Failed. */
			return error;
		}

		/* Handles the admission condition. */
		admission = drv_xhci_endpoint_reset_admit(
			endpoint->active != NULL, endpoint->recovering,
			endpoint->halt_publishing);
		if (admission == DRV_XHCI_ENDPOINT_RESET_ACQUIRE) {
			/* Classifies the current input character. */
			if (c->endpoint_recoveries_busy == UINT_MAX)
				__builtin_trap();
			endpoint->recovering = 1U;
			c->endpoint_recoveries_busy++;
			spin_unlock_irqrestore(&c->active_lock, irq);
			break;
		}

		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Handles the admission condition. */
		if (admission != DRV_XHCI_ENDPOINT_RESET_WAIT_PUBLICATION)
			return EBUSY;

		/*
		 * drv_usb_urb_drain() may observe the core HCD reference drop
		 * just before this completion thread releases its halt
		 * publication owner. Join only that bounded handoff; every
		 * other recovery remains EBUSY.
		 */
		if (clock_ticks() - wait_started >=
		    kern_ms_to_ticks(XHCI_WAIT_MS))
			return EBUSY;
		kern_thread_yield();
	}

	error = xhci_endpoint_recover(c, d, endpoint, dci);
	irq = spin_lock_irqsave(&c->active_lock);

	/* Checks the operation status. */
	if (error == 0 &&
	    (d->quiescing || c->controller_stopping || c->dma_quiesced))
		error = ENODEV;

	/* The device and the host are reset together, so the series of errors starts again. */
	if (error == 0)
		endpoint->transaction_errors = 0;
	xhci_recovery_leave_locked(c, endpoint);

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes the state and the buffer one request needs. */
static struct xhci_request *
xhci_request_alloc(
	struct xhci_controller *c,
	struct drv_usb_hcd *h,
	size_t length,
	unsigned flags,
	struct drv_usb_urb *urb,
	int *error)
{
	struct xhci_request *request;
	enum drv_xhci_reserve_action action;
	unsigned long irq;
	int allocation_error;

	struct xhci_urb_reservation *reservation;

	/*
	 * Borrows this URB's normal reserve without consuming the reclaim
	 * reserve.
	 */

	/* Handles the reservation availability. */
	reservation = drv_usb_urb_transfer_reservation(urb);
	if (reservation != NULL) {
		/* Handles the reservation condition. */
		irq = spin_lock_irqsave(&c->active_lock);
		if (reservation->busy || length > reservation->capacity) {
			*error = reservation->busy ? EBUSY : EMSGSIZE;
			spin_unlock_irqrestore(&c->active_lock, irq);

			/* Reports that no result is available. */
			return NULL;
		}

		/* Handles the reservation condition. */
		if (reservation->generation == UINT64_MAX) {
			*error = EOVERFLOW;
			spin_unlock_irqrestore(&c->active_lock, irq);

			/* Reports that no result is available. */
			return NULL;
		}

		reservation->generation++;
		reservation->busy = 1U;
		spin_unlock_irqrestore(&c->active_lock, irq);
		request = &reservation->request;
		kern_memset(request, 0, sizeof(*request));
		request->reservation = reservation;
		request->reservation_generation = reservation->generation;
		request->bounce = reservation->backing;
		request->vector = reservation->vector;
		request->staging =
			reservation->vector != NULL
				? drv_dma_vector_address(reservation->vector)
				: reservation->backing.address;
		*error = 0;
		/* Returns the computed result. */
		return request;
	}

	/* Checks the active flags. */
	if ((flags & DRV_USB_URB_RECLAIM_SAFE) != 0) {
		irq = spin_lock_irqsave(&c->active_lock);

		/* Handles the action condition. */
		action = drv_xhci_reserve_action(
			1, length, c->transfer_reserve.size,
			c->transfer_reserve.address != NULL,
			c->transfer_reserve_busy != 0);
		if (action != DRV_XHCI_RESERVE_USE) {
			spin_unlock_irqrestore(&c->active_lock, irq);
			*error = action == DRV_XHCI_RESERVE_BUSY ? EBUSY
				 : length > DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE
					 ? EMSGSIZE
					 : ENOMEM;

			/* Reports that no result is available. */
			return NULL;
		}

		c->transfer_reserve_busy = 1U;
		spin_unlock_irqrestore(&c->active_lock, irq);
		request = &c->transfer_request;
		kern_memset(request, 0, sizeof(*request));
		request->reserved = 1U;
		request->bounce = c->transfer_reserve;
		request->staging = request->bounce.address;
		*error = 0;
		/* Returns the computed result. */
		return request;
	}

	/* Handles the request availability. */
	request = kern_malloc(sizeof(*request));
	if (request == NULL) {
		*error = ENOMEM;
		/* Reports that no result is available. */
		return NULL;
	}

	io_stats_record(IO_XHCI_REQUEST_ALLOC, sizeof(*request));
	kern_memset(request, 0, sizeof(*request));

	/* Checks the operation status. */
	allocation_error = drv_dma_alloc_coherent(
		h->dma, length != 0 ? length : 8U, 64U, &request->bounce);
	if (allocation_error != 0) {
		kern_free(request);
		*error = allocation_error;
		/* Reports that no result is available. */
		return NULL;
	}

	*error = 0;
	request->staging = request->bounce.address;

	/* Returns the computed result. */
	return request;
}

/* Gives a request's state and buffer back. */
static void
xhci_request_release(
	struct xhci_controller *c,
	struct xhci_request *request)
{
	unsigned long irq;

	struct xhci_urb_reservation *reservation;

	/*
	 * Retires a normal reserved request while preserving its permanent
	 * backing.
	 */

	/* Handles the reservation availability. */
	reservation = request->reservation;
	if (reservation != NULL) {
		irq = spin_lock_irqsave(&c->active_lock);

		/* Handles the endpoint availability. */
		if (!reservation->busy ||
		    request->reservation_generation !=
			    reservation->generation ||
		    request->queued) {
			spin_unlock_irqrestore(&c->active_lock, irq);
			__builtin_trap();
		}

		kern_memset(request, 0, sizeof(*request));
		reservation->busy = 0;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Returns the computed result. */
		return;
	}

	/* Handles the request condition. */
	if (!request->reserved) {
		drv_dma_free_coherent(c->hcd.dma, &request->bounce);
		kern_free(request);

		/* Returns the computed result. */
		return;
	}

	/* Handles the endpoint availability. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (request->queued) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		__builtin_trap();
	}

	/* Classifies the current input character. */
	if (!c->transfer_reserve_busy) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		__builtin_trap();
	}

	kern_memset(request, 0, sizeof(*request));
	c->transfer_reserve_busy = 0;

	spin_unlock_irqrestore(&c->active_lock, irq);
}

/* Joins the gate that keeps submissions out of a teardown. */
static int
xhci_submission_enter(
	struct xhci_controller *c)
{
	unsigned long irq;

	/* Classifies the current input character. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (c->controller_stopping || c->dma_quiesced) {
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Failed. */
		return ENODEV;
	}

	/* Classifies the current input character. */
	if (c->submissions_busy == UINT_MAX) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		__builtin_trap();
	}

	c->submissions_busy++;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Succeeded. */
	return 0;
}

/* Joins the gate that keeps operations out of a teardown. */
static int
xhci_operation_enter(
	struct xhci_controller *c)
{
	unsigned long irq;

	/* Waits out a suspend: operations need the running controller. */
	irq = spin_lock_irqsave(&c->active_lock);
	while (c->suspend_state != XHCI_SUSPEND_NONE) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_sleep_ms(XHCI_LINK_WAIT_MS);
		irq = spin_lock_irqsave(&c->active_lock);
	}

	/* Classifies the current input character. */
	if (c->controller_stopping || c->dma_quiesced) {
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Failed. */
		return ENODEV;
	}

	/* Classifies the current input character. */
	if (c->operations_busy == UINT_MAX) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		__builtin_trap();
	}

	c->operations_busy++;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Succeeded. */
	return 0;
}

/* Leaves that gate. */
static void
xhci_operation_leave(
	struct xhci_controller *c)
{
	unsigned long irq;

	/* Classifies the current input character. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (c->operations_busy == 0) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		__builtin_trap();
	}

	c->operations_busy--;

	spin_unlock_irqrestore(&c->active_lock, irq);
}

/* Reserves an idle URB's request and DMA, aligned to avoid a 64 KiB control boundary. */
static int
xhci_urb_reserve(
	struct drv_usb_hcd *hcd,
	struct drv_usb_urb *urb,
	size_t capacity,
	void **result)
{
	struct xhci_controller *controller;
	struct xhci_urb_reservation *reservation;
	size_t alignment;
	int error;

	/* Holds the controller operation barrier while allocating backing. */
	if (result == NULL || capacity == 0 ||
	    capacity > DRV_USB_TRANSFER_RESERVE_MAX_SIZE) {
		/* Failed. */
		return EINVAL;
	}
	*result = NULL;
	controller = hcd_controller(hcd);

	/* Checks the operation status. */
	error = xhci_operation_enter(controller);
	if (error != 0)
		return error;

	/* Handles the reservation availability. */
	reservation = kern_malloc(sizeof(*reservation));
	if (reservation == NULL) {
		xhci_operation_leave(controller);

		/* Failed. */
		return ENOMEM;
	}

	kern_memset(reservation, 0, sizeof(*reservation));
	reservation->capacity = capacity;

	/* Checks the drv usb urb endpoint result. */
	if (drv_usb_urb_endpoint(urb) != NULL &&
	    drv_usb_endpoint_type(drv_usb_urb_endpoint(urb)) ==
		    DRV_USB_TRANSFER_BULK) {
		/* Checks the operation status. */
		error = drv_dma_vector_create(hcd->dma, capacity,
					      &reservation->vector);
		if (error == 0) {
			*result = reservation;
			xhci_operation_leave(controller);

			/* Succeeded. */
			return 0;
		}

		/* Checks the operation status. */
		if (error != EOPNOTSUPP) {
			kern_free(reservation);
			xhci_operation_leave(controller);

			/* Failed. */
			return error;
		}
	}

	/*
	 * Aligns each power-of-two bounded payload inside one transfer
	 * boundary.
	 */
	alignment = 64U;
	/* Continue while the operation condition remains true. */
	while (alignment < capacity)
		alignment *= 2U;

	/* Checks the operation status. */
	error = drv_dma_alloc_coherent(hcd->dma, capacity, alignment,
				       &reservation->backing);
	if (error != 0) {
		kern_free(reservation);
		xhci_operation_leave(controller);

		/* Failed. */
		return error;
	}

	*result = reservation;
	xhci_operation_leave(controller);

	/* Returns the idle reservation to its URB owner. */
	return 0;
}

/* Shares the reservation's lifetime-stable CPU staging with USB core. */
static void *
xhci_urb_reserve_buffer(
	struct drv_usb_hcd *hcd,
	void *opaque,
	size_t *capacity)
{
	void *function_result;
	struct xhci_urb_reservation *reservation;

	(void)hcd;

	/* Handles the reservation availability. */
	reservation = opaque;
	if (reservation == NULL || capacity == NULL)
		return NULL;
	*capacity = reservation->capacity;
	/* Computes the function result. */
	function_result = reservation->vector != NULL
				  ? drv_dma_vector_address(reservation->vector)
				  : reservation->backing.address;

	/* Returns the computed result. */
	return function_result;
}

/* Frees an URB reservation only after all HCD references and DMA have retired. */
static void
xhci_urb_unreserve(
	struct drv_usb_hcd *hcd,
	void *opaque)
{
	struct xhci_urb_reservation *reservation;

	/* Handles the reservation availability. */
	reservation = opaque;
	if (reservation == NULL)
		return;

	/* Handles the reservation condition. */
	if (reservation->busy)
		__builtin_trap();

	/* Handles the vector availability. */
	if (reservation->vector != NULL) {
		/* Checks the drv dma vector free result. */
		if (drv_dma_vector_free(reservation->vector) != 0)
			KERN_FATAL("xHCI reservation DMA retirement failed");
	} else {
		drv_dma_free_coherent(hcd->dma, &reservation->backing);
	}

	kern_free(reservation);
}

/* Leaves the submission gate. */
static void
xhci_submission_leave(
	struct xhci_controller *c)
{
	unsigned long irq;

	/* Classifies the current input character. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (c->submissions_busy == 0) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		__builtin_trap();
	}

	c->submissions_busy--;

	spin_unlock_irqrestore(&c->active_lock, irq);
}

/* Puts one transfer on the ring of its endpoint. */
static int
xhci_urb_enqueue(
	struct drv_usb_hcd *h,
	struct drv_usb_urb *u)
{
	uint64_t setup;
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d = xhci_usb_device(drv_usb_urb_device(u));
	struct xhci_endpoint *ep;
	struct xhci_request *r;
	struct drv_xhci_trb_words setup_words = {0};
	struct drv_xhci_trb_words data_words = {0};
	struct drv_xhci_trb_words status_words = {0};
	enum drv_xhci_control_data control_data = DRV_XHCI_CONTROL_NO_DATA;
	const struct drv_usb_control_request *q =
		drv_usb_urb_control_request(u);
	size_t length = drv_usb_urb_length(u);
	uint64_t dma;
	unsigned dci, maximum_packet_size = 0, normal_count = 0;
	unsigned depth, queued, state;
	enum drv_xhci_submit_refusal refusal;
	unsigned long irq;
	int e, input, zero_packet = 0;
	int bulk, zero_requested;
	enum drv_usb_transfer_type transfer_type;
	enum drv_usb_transfer_type endpoint_type;
	unsigned waited_for;
	unsigned urb_flags;

	/* Handles the e condition. */
	e = xhci_submission_enter(c);
	if (e != 0)
		return e;

	/* Checks the current descriptor. */
	if (!d) {
		xhci_submission_leave(c);

		/* Failed. */
		return ENODEV;
	}

	/* Handles the dci condition. */
	dci = q ? 1U
		: ((drv_usb_endpoint_address(drv_usb_urb_endpoint(u)) & 15U) *
			   2U +
		   (drv_usb_endpoint_is_input(drv_usb_urb_endpoint(u)) ? 1U
								       : 0U));
	if (dci == 0 || dci >= 32U) {
		xhci_submission_leave(c);

		/* Failed. */
		return EINVAL;
	}

	ep = &d->endpoints[dci];

	/* An isochronous endpoint queues on its FIFO. */
	if (q == NULL && ep->isoch != NULL) {
		e = xhci_isoch_enqueue(c, h, d, ep, dci, u);
		return e;
	}

	/* Handles the q availability. */
	if (q == NULL) {
		/* Handles the maximum packet size condition. */
		maximum_packet_size = drv_usb_endpoint_max_packet_size(
					      drv_usb_urb_endpoint(u)) &
				      0x7ffU;
		if (maximum_packet_size == 0) {
			xhci_submission_leave(c);

			/* Failed. */
			return EINVAL;
		}
	}

	/* How many requests the endpoint may have queued. */
	depth = xhci_queue_depth(ep, u);

	irq = spin_lock_irqsave(&c->active_lock);

	/*
	 * The endpoint takes another request while it has fewer than its
	 * depth, no other submit builds a TD on it (recovering), and no cancel
	 * of its queue runs or has failed.
	 */
	if (!ep->enabled || d->quiescing || c->controller_stopping ||
	    ep->queue.count >= depth || ep->recovering ||
	    ep->retry_pending ||
	    (ep->active != NULL && ep->active->cancelling != 0)) {
		e = !ep->enabled || d->quiescing || c->controller_stopping
			    ? ENODEV
			    : EBUSY;
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_submission_leave(c);

		/* Returns the computed result. */
		return e;
	}

	if (xhci_stream_ring(ep, drv_usb_urb_stream_id(u)) == NULL) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_submission_leave(c);
		return EINVAL;
	}

	/* Classifies the current input character. */
	if (c->endpoint_recoveries_busy == UINT_MAX)
		__builtin_trap();
	ep->recovering = 1U;
	c->endpoint_recoveries_busy++;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Handles the r availability. */
	r = xhci_request_alloc(c, h, length, drv_usb_urb_flags(u), u, &e);
	if (r == NULL) {
		irq = spin_lock_irqsave(&c->active_lock);
		xhci_recovery_leave_locked(c, ep);
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_submission_leave(c);

		/* Returns the computed result. */
		return e;
	}

	r->urb = u;
	r->device = d;
	r->endpoint = ep;
	r->stream_id = drv_usb_urb_stream_id(u);
	r->ring = xhci_stream_ring(ep, r->stream_id);
	r->length = length;
	r->input = q ? (q->request_type & DRV_USB_DIR_IN) != 0
		     : drv_usb_endpoint_is_input(drv_usb_urb_endpoint(u));

	/* Checks the drv usb urb buffer result. */
	if (!r->input && length && r->staging != drv_usb_urb_buffer(u)) {
		kern_memcpy(r->staging, drv_usb_urb_buffer(u), length);
		io_stats_record(IO_XHCI_BOUNCE_COPY, length);
	}

	/* Checks the drv usb urb buffer result. */
	if (length != 0 && r->staging == drv_usb_urb_buffer(u))
		io_stats_record(IO_XHCI_SHARED_STAGING, length);
	dma = r->bounce.device_address;
	input = r->input;

	/* Whether a suspend waits for this transfer: its doorbell rings while the suspend waits. */
	endpoint_type = drv_usb_endpoint_type(drv_usb_urb_endpoint(u));
	waited_for = (unsigned)drv_xhci_suspend_waits_for(
		endpoint_type == DRV_USB_TRANSFER_INTERRUPT ? 1U : 0U,
		endpoint_type == DRV_USB_TRANSFER_BULK ? 1U : 0U,
		input != 0 ? 1U : 0U);

	/* Handles the q availability. */
	if (q == NULL) {
		/* Handles the vector availability. */
		if (r->vector != NULL) {
			/* Handles the e condition. */
			e = xhci_sg_plan(r, length);
			if (e != 0) {
				xhci_request_release(c, r);
				irq = spin_lock_irqsave(&c->active_lock);
				xhci_recovery_leave_locked(c, ep);
				spin_unlock_irqrestore(&c->active_lock, irq);
				xhci_submission_leave(c);

				/* Returns the computed result. */
				return e;
			}

			normal_count = r->normal_count;
		} else {
			normal_count = normal_trb_count(dma, length);
		}

		/*
		 * A bulk OUT payload of whole packets whose class driver asked
		 * for a terminating zero-length packet gets a second TD for it.
		 */
		transfer_type = drv_usb_endpoint_type(drv_usb_urb_endpoint(u));
		urb_flags = drv_usb_urb_flags(u);
		bulk = 0;
		if (transfer_type == DRV_USB_TRANSFER_BULK)
			bulk = 1;
		zero_requested = 0;
		if ((urb_flags & DRV_USB_URB_ZERO_PACKET) != 0)
			zero_requested = 1;
		zero_packet = drv_xhci_normal_zero_packet(
			bulk,
			input,
			length,
			zero_requested,
			maximum_packet_size);
	}

	/*
	 * The request remembers its zero-length TD, so that the payload TD's
	 * event leaves it waiting for that TD's event (transfer_claim).
	 */
	r->zero_packet = zero_packet ? 1U : 0U;
	r->payload_seen = 0;

	/* Handles the q condition. */
	if ((!q && (normal_count >= XHCI_RING_TRBS - 1U ||
		    (zero_packet && normal_count >= XHCI_RING_TRBS - 2U))) ||
	    (q && length != 0 &&
	     (length > 0x10000U || (dma & 0xffffU) + length > 0x10000U))) {
		xhci_request_release(c, r);
		irq = spin_lock_irqsave(&c->active_lock);
		xhci_recovery_leave_locked(c, ep);
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_submission_leave(c);

		/* Failed. */
		return EOVERFLOW;
	}

	/* Handles the q availability. */
	if (q != NULL) {
		setup = 0;

		kern_memcpy(&setup, q, sizeof(*q));

		/* Checks the drv xhci control setup words result. */
		control_data = length == 0 ? DRV_XHCI_CONTROL_NO_DATA
			       : input	   ? DRV_XHCI_CONTROL_DATA_IN
					   : DRV_XHCI_CONTROL_DATA_OUT;
		if (!drv_xhci_control_setup_words(setup, control_data,
						  &setup_words) ||
		    (length != 0 &&
		     !drv_xhci_control_data_words(dma, (uint32_t)length,
						  control_data, &data_words)) ||
		    !drv_xhci_control_status_words(control_data,
						   &status_words)) {
			xhci_request_release(c, r);
			irq = spin_lock_irqsave(&c->active_lock);
			xhci_recovery_leave_locked(c, ep);
			spin_unlock_irqrestore(&c->active_lock, irq);
			xhci_submission_leave(c);

			/* Failed. */
			return EINVAL;
		}
	}

	r->slot = d->slot;
	r->dci = dci;
	r->port = drv_usb_device_port(drv_usb_urb_device(u));

	/*
	 * EP0 retains implicit checked recovery because a control STALL is not
	 * core-latched.  Every nonzero endpoint must already be Running; only
	 * the explicit endpoint_reset callback may issue its recovery commands.
	 */
	if (q != NULL) {
		e = xhci_endpoint_recover(c, d, ep, dci);
	} else {
		state = xhci_endpoint_state(c, d, dci);
		refusal = drv_xhci_submit_refusal(
			0U,
			0U,
			(enum drv_xhci_endpoint_state)state);
		e = xhci_submit_refusal_error(refusal);
	}
	irq = spin_lock_irqsave(&c->active_lock);

	/*
	 * Behind other TDs the head may have halted the endpoint while this TD
	 * was built: its event has been taken by now, and the endpoint's
	 * context says Halted, so the state is read again under the lock.  An
	 * endpoint whose halt is still being published to the core is refused
	 * as halted, the same answer the core gives once it has latched it.
	 */
	if (e == 0 && q == NULL && ep->queue.count != 0) {
		state = xhci_endpoint_state(c, d, dci);
		refusal = drv_xhci_submit_refusal(
			ep->halt_publishing,
			ep->retry_pending,
			(enum drv_xhci_endpoint_state)state);
		e = xhci_submit_refusal_error(refusal);
	}

	/* The endpoint state, the depth or a cancel may have changed while the TD was built. */
	if (e != 0 || ep->queue.count >= depth || d->quiescing ||
	    c->controller_stopping ||
	    (ep->active != NULL && ep->active->cancelling != 0)) {
		/* Handles the e condition. */
		if (e == 0) {
			e = d->quiescing || c->controller_stopping ? ENODEV
								   : EBUSY;
		}

		xhci_recovery_leave_locked(c, ep);
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_request_release(c, r);
		xhci_submission_leave(c);

		/* Returns the computed result. */
		return e;
	}

	r->first_trb = r->ring->enqueue;
	r->trb_count = q != NULL ? (length ? 3U : 2U)
				 : normal_count + (zero_packet ? 1U : 0U);

	/*
	 * Queues the request behind those on the ring; a ring without room
	 * for its TD refuses it, and the class driver submits it again later.
	 */
	queued = ep->queue.count;
	e = xhci_request_publish_locked(c, r, depth);
	if (e != 0) {
		xhci_recovery_leave_locked(c, ep);
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_request_release(c, r);
		xhci_submission_leave(c);

		/* Failed: no room. */
		return e;
	}

	/*
	 * Behind other TDs the controller may already be running the ring, so
	 * the TD's first TRB is handed over last (ring_release_held).
	 */
	if (queued != 0)
		r->ring->hold_first = 1U;

	/*
	 * Publish the request, its URB association, the complete TD, and its
	 * doorbell under one barrier.  Teardown takes this same lock and must
	 * never observe a half-built request which it could cancel and free.
	 */
	drv_usb_urb_set_hcd_data(u, r);

	/* Handles the q condition. */
	if (q) {
		ring_push(r->ring,
			  (uint64_t)setup_words.parameter_low |
				  ((uint64_t)setup_words.parameter_high << 32),
			  setup_words.status, setup_words.control);

		/* Checks the current data length. */
		if (length) {
			ring_push(r->ring,
				  (uint64_t)data_words.parameter_low |
					  ((uint64_t)data_words.parameter_high
					   << 32),
				  data_words.status, data_words.control);
		}

		(void)ring_push(
			r->ring,
			(uint64_t)status_words.parameter_low |
				((uint64_t)status_words.parameter_high << 32),
			status_words.status, status_words.control);
	} else {
		/* Handles the vector availability. */
		if (r->vector != NULL) {
			xhci_sg_enqueue(r->ring, r, input,
					maximum_packet_size, zero_packet);

			/* Handles the r condition. */
			if (r->normal_count > 1U)
				io_stats_record(IO_XHCI_SG_TD, length);
		} else {
			(void)enqueue_normal(r->ring, dma, length, input,
					     maximum_packet_size, zero_packet);
		}
	}

	/* Hands over a first TRB held back. */
	ring_release_held(r->ring);

	/*
	 * Rings the endpoint, except while a suspend holds it: the suspend's
	 * wait lets the transfers it waits for finish, and the resume rings
	 * every endpoint.
	 */
	if (drv_xhci_submit_rings(
		    c->suspend_state == XHCI_SUSPEND_GATED ? 1U : 0U,
		    c->suspend_state == XHCI_SUSPEND_HALTED ? 1U : 0U,
		    c->suspend_retry_open, waited_for))
		xhci_ring_doorbell(c, d->slot, dci | (r->stream_id << 16));

	/* Leaves the endpoint's recovery window. */
	xhci_recovery_leave_locked(c, ep);

	spin_unlock_irqrestore(&c->active_lock, irq);

	xhci_submission_leave(c);

	/* Succeeded. */
	return 0;
}

/* Reads the state the controller keeps for one endpoint. */
static unsigned
xhci_endpoint_state(
	struct xhci_controller *c,
	struct xhci_device *d,
	unsigned dci)
{
	volatile uint32_t *context;

	/* Handles the d availability. */
	if (d == NULL || dci == 0 || dci >= 32U ||
	    d->output_context.address == NULL) {
		/* Returns the computed result. */
		return 7U;
	}
	context = (volatile uint32_t *)((uint8_t *)d->output_context.address +
					(size_t)dci * c->context_size);
	kern_io_read_barrier();

	/* Returns the computed result. */
	return context[0] & 7U;
}

/*
 * Logs retained controller state after cancellation fails. Normal interrupt
 * polling timeouts do not need a ring snapshot. Pending events can explain
 * a completion that was posted but never consumed.
 */
static void
xhci_cancel_diagnose(
	struct xhci_controller *c,
	const struct xhci_request *r)
{
	unsigned pending, index, cycle, first_type;
	unsigned dequeue;
	uint32_t control, iman, usbsts, erdp;
	uint32_t fault_status;
	bool enabled;

	/* Prevents the local IRQ consumer from reentering this event lock. */
	enabled = kern_irq_disable();
	event_lock(c);

	/* A reported controller fault already explains why DMA cannot be trusted. */
	fault_status = __atomic_load_n(&c->irq_fault_status, __ATOMIC_ACQUIRE);
	if (fault_status != 0U) {
		event_unlock(c);
		if (enabled)
			kern_irq_enable();
		return;
	}

	/* Counts the events the controller posted that nobody has taken yet. */
	pending = 0;
	first_type = 0;
	dequeue = c->event_dequeue;
	index = dequeue;
	cycle = c->event_cycle;
	for (;;) {
		control = c->events[index].control;
		if ((control & 1U) != cycle)
			break;
		if (pending == 0)
			first_type = (control >> 10) & 0x3fU;
		pending++;
		if (++index == XHCI_RING_TRBS) {
			index = 0;
			cycle ^= 1U;
		}
		if (pending == XHCI_RING_TRBS)
			break;
	}

	iman = rd32(c->runtime, 0x20U);
	erdp = rd32(c->runtime, 0x38U);
	usbsts = rd32(c->operational, XHCI_USBSTS);

	event_unlock(c);

	/* Restores the caller's interrupt delivery before formatting diagnostics. */
	if (enabled)
		kern_irq_enable();

	/* Reports the protected cursor together with its retained hardware state. */
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: cancel slot=%u endpoint=%u pending-events=%u "
			"first-type=%u iman=%x usbsts=%x erdp=%x dequeue=%u "
			"command-busy=%u irq-busy=%u\n",
			r->slot,
			r->dci,
			pending,
			first_type,
			iman,
			usbsts,
			erdp,
			dequeue,
			__atomic_load_n(&c->command_busy, __ATOMIC_ACQUIRE),
			__atomic_load_n(&c->irq_busy, __ATOMIC_ACQUIRE));
}

/*
 * Cancels a request, and with it every other request queued on its
 * endpoint (the caller has marked them all cancelling): Stop Endpoint and
 * Set TR Dequeue to the producer empty the ring.  On success r is detached
 * and released for the caller to publish, and the others are completed
 * with others, in queue order, through the completion list.  On failure
 * every request stays queued with its DMA.
 */
static int
xhci_cancel_request(
	struct xhci_controller *c,
	struct xhci_device *d,
	struct xhci_request *r,
	enum drv_usb_urb_status others)
{
	struct xhci_endpoint *ep = r->endpoint;
	enum drv_xhci_cancel_action action;
	enum drv_xhci_cancel_action previous_action =
		DRV_XHCI_CANCEL_QUIESCE_CONTROLLER;
	enum drv_xhci_endpoint_state state;
	enum drv_xhci_endpoint_state previous_state =
		(enum drv_xhci_endpoint_state)UINT32_MAX;
	uint64_t dequeue;
	unsigned attempt, completion = 0;
	unsigned busy;
	unsigned long irq;
	int error = EIO, releasable = 0;
	int unlinked;
	int aborted;

	/* Process each element required by the operation. */
	for (attempt = 0; attempt < 8U; attempt++) {
		state = (enum drv_xhci_endpoint_state)xhci_endpoint_state(
			c, d, r->dci);

		/* Handles the attempt condition. */
		action = drv_xhci_cancel_action(state, c->dma_quiesced != 0);
		if (attempt != 0 && state == previous_state &&
		    action == previous_action) {
			error = EIO;
			goto retain;
		}

		previous_state = state;
		previous_action = action;
		completion = 0;
		/* Dispatch the selected operation case. */
		switch (action) {
		case DRV_XHCI_CANCEL_COMPLETE:
			releasable =
				drv_xhci_request_resources_releasable(0, 1);
			goto release;
		case DRV_XHCI_CANCEL_STOP_ENDPOINT:
			error = command_ex(c, 0, 0,
					   XHCI_TRB_TYPE(15) | (r->dci << 16) |
						   XHCI_TRB_SLOT(d->slot),
					   NULL, &completion);
			break;
		case DRV_XHCI_CANCEL_RESET_ENDPOINT:
			/*
			 * Set TR Dequeue below drops the cancelled TDs, and the
			 * device was told nothing, so the host keeps its data
			 * toggle and sequence (TSP) to stay equal to the
			 * device's.  Only the endpoint's own clear_halt resets
			 * both sides together.  EP0 has no halt latch and is
			 * reset as before.
			 */
			error = command_ex(c, 0, 0,
					   drv_xhci_reset_endpoint_control(
						   d->slot, r->dci,
						   r->dci != 1U ? 1U : 0U),
					   NULL, &completion);
			break;
		case DRV_XHCI_CANCEL_SET_TR_DEQUEUE:
			/*
			 * Every TD queued on the endpoint is cancelled with
			 * it, so the producer is the first safe dequeue
			 * position after them all.  Keep the owners published
			 * until this command completes so the same ring slots
			 * cannot be reused after a software-only unlink.
			 */
			dequeue = r->ring->dma.device_address +
				  (uint64_t)r->ring->enqueue *
					  sizeof(struct xhci_trb);
			dequeue |= r->ring->cycle ? 1U : 0U;

			/* Checks the operation status. */
			if (r->stream_id != 0)
				dequeue |= 2U;
			error = command_ex(c, dequeue, r->stream_id << 16,
					   XHCI_TRB_TYPE(16) | (r->dci << 16) |
						   XHCI_TRB_SLOT(d->slot),
					   NULL, &completion);
			if (error == 0) {
				/*
				 * Set TR Dequeue is the DMA-ownership boundary.
				 * A normal cancellation must restart the
				 * emptied endpoint before it can accept another
				 * TD.  Disconnect has permanently closed core
				 * admission, so demanding Running from an
				 * absent endpoint would retain an already
				 * retired request forever.
				 */
				if (drv_xhci_cancel_post_dequeue_action(
					    drv_usb_device_is_tearing_down(
						    drv_usb_urb_device(
							    r->urb))) ==
				    DRV_XHCI_POST_DEQUEUE_RELEASE_REQUEST) {
					releasable =
						drv_xhci_request_resources_releasable(
							1, 0);
					goto release;
				}

				/* Checks the operation status. */
				error = xhci_endpoint_restart_empty(c, d, ep,
								    r->dci, r->stream_id);
				if (error == 0) {
					releasable =
						drv_xhci_request_resources_releasable(
							1, 0);
					goto release;
				}
			}

			break;
		case DRV_XHCI_CANCEL_QUIESCE_CONTROLLER:
		default:
			error = EIO;
			goto retain;
		}

		/*
		 * Context State Error means software raced a hardware state
		 * transition.  Re-read the output context; never blindly accept
		 * it.
		 */
		if (error != 0 && completion != 19U)
			goto retain;
	}

	error = EIO;

retain:

	/* Every request still queued keeps its DMA, marked as a failed cancel. */
	irq = spin_lock_irqsave(&c->active_lock);

	if (r->queued)
		xhci_queue_mark_cancelling_locked(ep, 2U);

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Captures ring state only when cancellation could not retire the request. */
	xhci_cancel_diagnose(c, r);
	kern_logf("xhci: slot %u endpoint %u port %u cancel failed (%d, "
		   "completion=%u, state=%u); request and DMA retained\n",
		   r->slot, r->dci, r->port, error, completion,
		   (unsigned)state);

	/* Failed. */
	return error;

release:

	/* Handles the releasable condition. */
	if (!releasable)
		goto retain;

	/* Takes the request out of the queue; the ring no longer holds its TD. */
	irq = spin_lock_irqsave(&c->active_lock);
	unlinked = xhci_request_unlink_locked(c, r);
	if (!unlinked) {
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Failed. */
		return EBUSY;
	}

	/* The others queued with it go to the completion list, their TDs gone with its. */
	aborted = ep->active != NULL;
	xhci_queue_abort_locked(c, ep, others);

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Detaches the request and gives its DMA back. */
	drv_usb_urb_set_hcd_data(r->urb, NULL);
	xhci_request_release(c, r);

	/* Publishes the others now, unless a command holds the ring: its end drains the list. */
	busy = __atomic_load_n(&c->command_busy, __ATOMIC_ACQUIRE);
	if (aborted && busy == 0U)
		xhci_completion_drain(c);

	/* Succeeded. */
	return 0;
}

/* Cancels one transfer that has not completed. */
static int
xhci_urb_dequeue(
	struct drv_usb_hcd *h,
	struct drv_usb_urb *u)
{
	int error;
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d;
	struct xhci_endpoint *endpoint;
	struct xhci_request *r;
	const struct drv_usb_control_request *control;
	unsigned dci;
	unsigned long irq;
	int position;

	/* Handles the d availability. */
	d = xhci_usb_device(drv_usb_urb_device(u));
	if (d == NULL)
		return ENODEV;
	control = drv_usb_urb_control_request(u);

	/* Handles the dci condition. */
	dci = control != NULL
		      ? 1U
		      : (drv_usb_endpoint_address(drv_usb_urb_endpoint(u)) &
			 15U) * 2U +
				(drv_usb_endpoint_is_input(
					 drv_usb_urb_endpoint(u))
					 ? 1U
					 : 0U);
	if (dci == 0 || dci >= 32U)
		return EINVAL;
	endpoint = &d->endpoints[dci];

	/* An isochronous URB's cancel empties its whole endpoint. */
	if (control == NULL && endpoint->isoch != NULL) {
		error = xhci_isoch_cancel(c, d, endpoint, dci, u, DRV_USB_URB_CANCELLED);
		return error;
	}

	/* Any other endpoint's queued requests. */
	irq = spin_lock_irqsave(&c->active_lock);

	/* The URB's request must be queued on this endpoint. */
	r = drv_usb_urb_hcd_data(u);
	position = drv_xhci_queue_find(&endpoint->queue, r);
	if (r == NULL || position < 0 || r->urb != u || r->device != d ||
	    r->dci != dci) {
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Failed: not queued here (it may be completing). */
		return EBUSY;
	}

	/* One cancel of the endpoint's queue at a time; every request is marked by it. */
	if (endpoint->active->cancelling == 1U) {
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Failed. */
		return EALREADY;
	}

	/*
	 * Cancelling one request cancels every request queued on the
	 * endpoint: the marks close submission until the cancel ends.
	 */
	xhci_queue_mark_cancelling_locked(endpoint, 1U);

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Empties the ring; the others end CANCELLED, this one is published by the core. */
	error = xhci_cancel_request(c, d, r, DRV_USB_URB_CANCELLED);

	/* Returns the computed result. */
	return error;
}

/* Stops one endpoint and waits for it to fall idle. */
static int
xhci_endpoint_quiesce(
	struct xhci_controller *c,
	struct xhci_device *d,
	unsigned dci)
{
	struct xhci_endpoint *endpoint = &d->endpoints[dci];
	unsigned attempt, completion = 0;
	unsigned state = DRV_XHCI_ENDPOINT_DISABLED;
	unsigned previous_state = UINT32_MAX;
	int error;

	/* Handles the endpoint condition. */
	if (!endpoint->enabled || c->dma_quiesced)
		return 0;
	/* Process each element required by the operation. */
	for (attempt = 0; attempt < 8U; attempt++) {
		/* Handles the attempt condition. */
		state = xhci_endpoint_state(c, d, dci);
		if (attempt != 0 && state == previous_state) {
			error = EIO;
			break;
		}

		previous_state = state;
		completion = 0;

		/* Handles the state condition. */
		if (state == DRV_XHCI_ENDPOINT_DISABLED)
			return 0;

		/* Handles the state condition. */
		if (state == DRV_XHCI_ENDPOINT_RUNNING) {
			error = command_ex(c, 0, 0,
					   XHCI_TRB_TYPE(15) | (dci << 16) |
						   XHCI_TRB_SLOT(d->slot),
					   NULL, &completion);
		} else if (state == DRV_XHCI_ENDPOINT_HALTED) {
			error = command_ex(c, 0, 0,
					   XHCI_TRB_TYPE(14) | (dci << 16) |
						   XHCI_TRB_SLOT(d->slot),
					   NULL, &completion);
		} else if (state == DRV_XHCI_ENDPOINT_STOPPED ||
			   state == DRV_XHCI_ENDPOINT_ERROR) {
			error = xhci_endpoint_dequeue_all(c, d, endpoint, dci, &completion);
			if (error == 0)
				return 0;
		} else {
			error = EIO;
		}

		/* Checks the operation status. */
		if (error != 0 && completion != 19U)
			break;
	}

	kern_logf("xhci: slot %u endpoint %u teardown quiesce failed (%d, "
		   "completion=%u, state=%u); slot retained\n",
		   d->slot, dci, error, completion, state);

	/* Returns the computed result. */
	return error != 0 ? error : EIO;
}

/* Stops every endpoint of a device and waits for them. */
static int
xhci_device_quiesce(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u)
{
	struct xhci_request *candidate;
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d = xhci_usb_device(u);
	struct xhci_request *r;
	struct drv_usb_urb *urb;
	uint32_t attempted = 0;
	unsigned completion = 0;
	unsigned dci, owned, wait_for_cancel;
	unsigned long irq;
	uint64_t wait_started;
	int busy;
	int error, first_error = 0;

	/* Handles the d availability. */
	if (d == NULL)
		return 0;

	/* Checks the current descriptor. */
	if (d->slot_disabled)
		return 0;

	/*
	 * Close admission before inspecting endpoint ownership.  A submit which
	 * entered first either publishes a complete TD or leaves its endpoint's
	 * recovery barrier before this loop proceeds.
	 */
	wait_started = clock_ticks();

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		irq = spin_lock_irqsave(&c->active_lock);
		d->quiescing = 1U;

		/* A retry that waits is left to the cancel below. */
		for (dci = 1; dci < 32U; dci++)
			d->endpoints[dci].retry_pending = 0;

		/* Checks the xhci device recovery busy locked result. */
		if (!xhci_device_recovery_busy_locked(d) &&
		    d->completions_busy == 0) {
			spin_unlock_irqrestore(&c->active_lock, irq);
			break;
		}

		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Checks the sched ticks result. */
		if (clock_ticks() - wait_started >=
		    kern_ms_to_ticks(XHCI_WAIT_MS)) {
			kern_logf("xhci: slot %u teardown completion barrier "
				   "timed out; ownership retained\n",
				   d->slot);

			/* Failed. */
			return EBUSY;
		}

		kern_thread_yield();
	}

	/* Every isochronous endpoint's URBs end DISCONNECTED; a retained one keeps the device. */
	for (dci = 1; dci < 32U; dci++) {
		irq = spin_lock_irqsave(&c->active_lock);
		busy = xhci_isoch_busy_locked(&d->endpoints[dci]);
		spin_unlock_irqrestore(&c->active_lock, irq);
		if (!busy)
			continue;
		error = xhci_isoch_cancel(c, d, &d->endpoints[dci], dci, NULL, DRV_USB_URB_DISCONNECTED);
		if (error != 0 && error != EBUSY && first_error == 0)
			first_error = error;
	}

	/*
	 * Drain every endpoint owned by this device.  A failed endpoint remains
	 * published and therefore quarantined, but cannot prevent a different
	 * endpoint from reaching its own checked cancellation boundary.
	 */
	wait_started = clock_ticks();

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		r = NULL;
		urb = NULL;
		wait_for_cancel = 0;
		irq = spin_lock_irqsave(&c->active_lock);
		/* Process each element required by the operation. */
		for (dci = 1; dci < 32U; dci++) {
			/* Handles the candidate availability. */
			candidate = d->endpoints[dci].active;
			if (candidate == NULL || (attempted & (1U << dci)) != 0)
				continue;

			/* Handles the candidate condition. */
			if (candidate->cancelling == 1U) {
				wait_for_cancel = 1U;
				continue;
			}

			/* Cancels the endpoint's whole queue: every request is marked. */
			xhci_queue_mark_cancelling_locked(&d->endpoints[dci], 1U);
			attempted |= 1U << dci;
			r = candidate;
			urb = candidate->urb;
			break;
		}

		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Handles the r availability. */
		if (r != NULL) {
			/* Checks the operation status. */
			error = xhci_cancel_request(c, d, r, DRV_USB_URB_DISCONNECTED);
			if (error != 0) {
				/* Checks the operation status. */
				if (first_error == 0)
					first_error = error;
			} else {
				/*
				 * The owner and DMA were detached by Stop
				 * Endpoint plus Set TR Dequeue (or by a fully
				 * quiesced controller).
				 */
				drv_usb_hcd_complete(
					h, urb, DRV_USB_URB_DISCONNECTED, 0);
			}

			continue;
		}

		/* Handles the wait for cancel condition. */
		if (!wait_for_cancel)
			break;

		/* Checks the sched ticks result. */
		if (clock_ticks() - wait_started >=
		    kern_ms_to_ticks(XHCI_WAIT_MS)) {
			/* Checks the operation status. */
			if (first_error == 0)
				first_error = EBUSY;
			break;
		}

		kern_thread_yield();
	}

	/* Checks the operation status. */
	if (first_error != 0)
		return first_error;

	/*
	 * A user cancellation can detach the hardware owner just before its USB
	 * terminal publication.  Do not Disable Slot inside that publication
	 * window.
	 */
	wait_started = clock_ticks();

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		owned = drv_usb_device_hcd_urb_count(u);
		irq = spin_lock_irqsave(&c->active_lock);
		completion = d->completions_busy;
		wait_for_cancel = xhci_device_request_busy_locked(d) ||
				  xhci_device_recovery_busy_locked(d);
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Handles the owned condition. */
		if (owned == 0 && completion == 0 && !wait_for_cancel)
			break;

		/* Checks the sched ticks result. */
		if (clock_ticks() - wait_started >=
		    kern_ms_to_ticks(XHCI_WAIT_MS)) {
			kern_logf("xhci: slot %u teardown timed out (URBs=%u "
				   "completion=%u endpoint=%u); ownership "
				   "retained\n",
				   d->slot, owned, completion, wait_for_cancel);

			/* Failed. */
			return EBUSY;
		}

		kern_thread_yield();
	}

	/* Process each element required by the operation. */
	for (dci = 1; dci < 32U; dci++) {
		/* Checks the operation status. */
		error = xhci_endpoint_quiesce(c, d, dci);
		if (error != 0)
			return error;
	}

	/* Classifies the current input character. */
	if (c->dma_quiesced) {
		d->slot_disabled =
			drv_xhci_device_resources_releasable(0, 1) ? 1U : 0U;

		/* Checks the current descriptor. */
		if (d->slot_disabled)
			xhci_default_owner_release(c, d);

		/* Returns the computed result. */
		return d->slot_disabled ? 0 : EIO;
	}

	/* Checks the operation status. */
	error = command_ex(c, 0, 0, XHCI_TRB_TYPE(10) | XHCI_TRB_SLOT(d->slot),
			   NULL, &completion);
	if (error != 0) {
		kern_logf("xhci: slot %u Disable Slot failed (%d, "
			   "completion=%u); rings and contexts retained\n",
			   d->slot, error, completion);

		/* Failed. */
		return error;
	}

	/* Checks the drv xhci device resources releasable result. */
	if (!drv_xhci_device_resources_releasable(1, 0))
		return EIO;
	d->slot_disabled = 1U;
	xhci_default_owner_release(c, d);

	/* Succeeded. */
	return 0;
}

/* Reports the frame number the bus stands at. */
static uint32_t
xhci_frame(
	struct drv_usb_hcd *h)
{
	uint32_t function_result;
	struct xhci_controller *c = hcd_controller(h);

	/* Computes the function result. */
	function_result = rd32(c->runtime, 0) & 0x3fffU;

	/* Returns the computed result. */
	return function_result;
}
/* Reports which root ports have changed. */
static int
xhci_root_status(
	struct drv_usb_hcd *h,
	void *b,
	size_t n,
	size_t *a)
{
	struct xhci_controller *c = hcd_controller(h);
	uint8_t *bits = b;
	unsigned p, bytes = (c->ports + 1U + 7U) / 8U;
	int forced;

	/* Handles the b condition. */
	if (!b || n < bytes)
		return EINVAL;
	kern_memset(bits, 0, bytes);
	/* Process each element required by the operation. */
	for (p = 0; p < c->ports; p++) {
		/* Checks the rd32 result. */
		if (rd32(c->operational, XHCI_PORTSC(p)) & XHCI_PORT_CHANGE)
			bits[(p + 1U) / 8U] |= (uint8_t)(1U << ((p + 1U) & 7U));

		/* A connection a reset after the sleep reports as changed. */
		forced = xhci_port_forced(c, p);
		if (forced)
			bits[(p + 1U) / 8U] |= (uint8_t)(1U << ((p + 1U) & 7U));
	}

	/* Handles the a condition. */
	if (a)
		*a = bytes;
	/* Succeeded. */
	return 0;
}
/* Serves one hub request against the root ports. */
static int
xhci_root_control(
	struct drv_usb_hcd *h,
	const struct drv_usb_control_request *r,
	void *b,
	size_t n,
	size_t *a)
{
	unsigned speed;
	uint32_t change;
	struct xhci_controller *c = hcd_controller(h);
	unsigned p;
	uint32_t s, v = 0;
	int forced;
	unsigned long irq;

	/* Handles the r condition. */
	if (!r || r->index < 1 || r->index > c->ports)
		return EINVAL;
	p = r->index - 1U;

	/* Handles the r condition. */
	s = rd32(c->operational, XHCI_PORTSC(p));
	if (r->request == 0 && b && n >= 4) {
		speed = (s >> 10) & 15U;

		/* Checks the current string state. */
		if (s & XHCI_PORT_CCS)
			v |= 1U;

		/* Checks the current string state. */
		if (s & XHCI_PORT_PED)
			v |= 2U;

		/* Checks the current string state. */
		if (s & XHCI_PORT_PR)
			v |= 0x10U;

		/* Checks the current string state. */
		if (s & XHCI_PORT_PP)
			v |= 0x100U;

		/* Handles the speed condition. */
		if (speed == 2U)
			v |= 0x200U;
		else if (speed == 3U)
			v |= 0x400U;
		else if (speed >= 4U)
			v |= 0x800U;

		/* Checks the current string state. */
		if (s & (1U << 17))
			v |= 0x10000U;

		/* A connection a reset after the sleep reports as changed. */
		forced = xhci_port_forced(c, p);
		if (forced)
			v |= 0x10000U;

		/* Checks the current string state. */
		if (s & (1U << 18))
			v |= 0x20000U;

		/* Checks the current string state. */
		if (s & (1U << 19))
			v |= 0x200000U;

		/* Checks the current string state. */
		if (s & (1U << 20))
			v |= 0x80000U;

		/* Checks the current string state. */
		if (s & (1U << 21))
			v |= 0x100000U;

		/* Checks the current string state. */
		if (s & (1U << 22))
			v |= 0x400000U;

		/* Checks the current string state. */
		if (s & (1U << 23))
			v |= 0x800000U;
		kern_memcpy(b, &v, 4);

		/* Handles the a condition. */
		if (a)
			*a = 4;
		/* Succeeded. */
		return 0;
	}

	/* Handles the r condition. */
	if (r->request == 3 && r->value == 4) {
		wr32(c->operational, XHCI_PORTSC(p),
		     (s & XHCI_PORT_PP) | XHCI_PORT_PR | XHCI_PORT_PP);

		/* Handles the a condition. */
		if (a)
			*a = 0;
		/* Succeeded. */
		return 0;
	}

	/* Handles the r condition. */
	if (r->request == 1) {
		/* Clearing the connection change also clears one a reset after the sleep reported. */
		if (r->value == 16 && p < 256U) {
			irq = spin_lock_irqsave(&c->active_lock);
			c->forced_port_change[p / 8U] &= (uint8_t)~(1U << (p % 8U));

			/*
			 * The change a warm reset given here raised is that reset's own:
			 * it ends the mark and leaves the count.  Any other is a real
			 * plug, which begins the count again.
			 */
			if ((c->warm_marked_ports[p / 8U] & (1U << (p % 8U))) != 0)
				c->warm_marked_ports[p / 8U] &= (uint8_t)~(1U << (p % 8U));
			else
				drv_xhci_warm_window_reset(&c->warm_windows[p]);
			spin_unlock_irqrestore(&c->active_lock, irq);
		}

		/* Handles the r condition. */
		change = 0;
		if (r->value == 16)
			change = 1U << 17;
		else if (r->value == 17)
			change = 1U << 18;
		else if (r->value == 19)
			change = 1U << 20;
		else if (r->value == 20)
			change = 1U << 21;
		else if (r->value == 21)
			change = 1U << 19;
		else if (r->value == 22)
			change = 1U << 22;
		else if (r->value == 23)
			change = 1U << 23;
		else if (r->value != 4)

			/* Failed. */
			return ENOTSUP;
		wr32(c->operational, XHCI_PORTSC(p),
		     (s & XHCI_PORT_PP) | change);

		/* Handles the a condition. */
		if (a)
			*a = 0;
		/* Succeeded. */
		return 0;
	}

	/* Handles the r condition. */
	if (r->request == 3 && r->value == 8) {
		wr32(c->operational, XHCI_PORTSC(p), XHCI_PORT_PP);

		/* Handles the a condition. */
		if (a)
			*a = 0;
		/* Succeeded. */
		return 0;
	}

	/* Failed. */
	return ENOTSUP;
}

/*
 * Clears the change bits of a root port that a PORTSC read showed, except
 * the connection change: that one is the USB core's, which reads it as the
 * device having gone and come back.
 */
static void
xhci_port_changes_ack(
	struct xhci_controller *c,
	unsigned index,
	uint32_t portsc)
{
	/* The change bits a write of one clears. */
	wr32(c->operational, XHCI_PORTSC(index),
	     drv_xhci_port_ack_value(portsc));
}

/*
 * Starts one reset of a root port, hot or warm, waits for it to end, and
 * then for the recovery time.  A lenient reset (a warm one, or the hot reset
 * of a SuperSpeed port) does not take the connection change its link
 * retraining raises for a change of the device, and does not clear it: the
 * USB core reads it afterwards.  It reports ETIMEDOUT when
 * the port did not end up enabled in U0, ENODEV when the device went away or
 * changed, and EIO when the register is not there.  The last PORTSC read is
 * left in portsc.
 */
static int
xhci_root_port_reset_attempt(
	struct xhci_controller *c,
	unsigned port,
	int warm,
	int lenient,
	uint32_t *portsc)
{
	enum drv_xhci_port_reset_decision decision;
	uint64_t recovery;
	uint64_t deadline;
	unsigned index;

	/* Starts the reset: a hot reset is PR, a warm reset is WPR, and PP stays on. */
	index = port - 1U;
	if (warm)
		wr32(c->operational, XHCI_PORTSC(index),
		     drv_xhci_port_warm_reset_value(*portsc));
	else
		wr32(c->operational, XHCI_PORTSC(index),
		     (*portsc & XHCI_PORT_PP) | XHCI_PORT_PP | XHCI_PORT_PR);
	deadline = clock_ticks() + kern_ms_to_ticks(XHCI_WAIT_MS);
	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		*portsc = rd32(c->operational, XHCI_PORTSC(index));

		/* Handles the decision condition. */
		decision = drv_xhci_port_reset_status(*portsc, lenient);
		if (decision == DRV_XHCI_PORT_RESET_SUCCESS) {
			xhci_port_changes_ack(c, index, *portsc);

			/* Handles the portsc condition. */
			*portsc = rd32(c->operational, XHCI_PORTSC(index));
			if (*portsc == UINT32_MAX)
				return EIO;

			/* Handles the portsc condition. */
			if (drv_xhci_port_reset_lost(*portsc, (unsigned)lenient)) {
				/* Failed. */
				return ENODEV;
			}

			/* A lenient reset is judged by its end state once the changes are taken. */
			if (lenient && ((*portsc & XHCI_PORT_PED) == 0 ||
			    (*portsc & XHCI_PORT_PLS_MASK) != 0)) {
				/* Failed. */
				return ETIMEDOUT;
			}

			/*
			 * One tick more than the interval guarantees at
			 * least one full recovery interval even when reset
			 * completes on a tick boundary.
			 */
			recovery = clock_ticks() +
				   kern_ms_to_ticks(XHCI_PORT_RECOVERY_MS) + 1U;

			/* Continue while the operation condition remains true. */
			while (clock_ticks() < recovery)
				kern_thread_yield();

			/*
			 * The mandatory recovery delay is part of reset.
			 * Preserve a detach/reinsert edge which arrives during
			 * that interval too.
			 */

			/* Handles the portsc condition. */
			*portsc = rd32(c->operational, XHCI_PORTSC(index));
			if (*portsc == UINT32_MAX)
				return EIO;

			/* Handles the portsc condition. */
			if (drv_xhci_port_reset_lost(*portsc, (unsigned)lenient)) {
				/* Failed. */
				return ENODEV;
			}
			kern_logf_debug(KERN_LOG_CLASS_USB,
					"xhci: port %u %s reset complete portsc=%08x\n",
					port, warm ? "warm" : "hot", *portsc);

			/* Succeeded. */
			return 0;
		}

		/* Handles the decision condition. */
		if (decision == DRV_XHCI_PORT_RESET_DISCONNECTED)
			return ENODEV;

		/* Handles the decision condition. */
		if (decision == DRV_XHCI_PORT_RESET_INVALID)
			return EIO;

		/* The reset ended and the port is not enabled in U0: no reason to wait the rest of the time. */
		if (decision == DRV_XHCI_PORT_RESET_FAILED)
			return ETIMEDOUT;

		/* Checks the sched ticks result. */
		if (clock_ticks() >= deadline)
			break;
		kern_thread_yield();
	}

	/* Failed. */
	return ETIMEDOUT;
}

/*
 * Resets one root port and waits for the device on it.  A reset that is
 * already running on the port (the worker's warm reset) ends first.
 *
 * A USB 3 link that is Inactive or in Compliance is given a warm reset,
 * which is the only reset that trains it again.  A USB 3 port whose hot
 * reset does not end in an enabled port in U0 is given one warm reset
 * after it; while a reset runs the connection bits are not trusted, since
 * a SuperSpeed link drops and raises them as it trains.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/core/hub.c (hub_port_reset):
 * a SuperSpeed port whose hot reset failed is given one warm reset.
 */
static int
xhci_root_port_reset(
	struct drv_usb_hcd *h,
	unsigned port)
{
	struct xhci_controller *c = hcd_controller(h);
	uint64_t deadline;
	uint32_t portsc;
	unsigned index;
	unsigned super;
	int warm;
	int warm_done;
	int error;

	/* Handles the port condition. */
	if (port == 0 || port > c->ports)
		return EINVAL;
	index = port - 1U;

	/* Handles the portsc condition. */
	portsc = rd32(c->operational, XHCI_PORTSC(index));
	if (portsc == UINT32_MAX)
		return EIO;

	/* A reset that already runs (the warm reset the port worker gave) ends first, for a limited time. */
	deadline = clock_ticks() + kern_ms_to_ticks(XHCI_WAIT_MS);
	while ((portsc & XHCI_PORT_PR) != 0 && clock_ticks() < deadline) {
		kern_thread_yield();
		portsc = rd32(c->operational, XHCI_PORTSC(index));
		if (portsc == UINT32_MAX)
			return EIO;
	}
	if ((portsc & XHCI_PORT_PR) != 0)
		return ETIMEDOUT;

	/* Handles the portsc condition. */
	if ((portsc & XHCI_PORT_CSC) != 0)
		return ENODEV;

	/* Handles the portsc condition. */
	if ((portsc & XHCI_PORT_CCS) == 0)
		return ENODEV;

	/* Handles the portsc condition. */
	if ((portsc & XHCI_PORT_CHANGE) != 0)
		xhci_port_changes_ack(c, index, portsc);

	/* Handles the portsc condition. */
	portsc = rd32(c->operational, XHCI_PORTSC(index));
	if (portsc == UINT32_MAX)
		return EIO;

	/* Handles the portsc condition. */
	if ((portsc & XHCI_PORT_CSC) != 0 || (portsc & XHCI_PORT_CCS) == 0)
		return ENODEV;

	/* Chooses the reset the link's state asks for, and remembers whether the port is SuperSpeed (its speed reads as zero once the reset has begun). */
	super = drv_xhci_port_speed_id(portsc) >= DRV_XHCI_PORTSC_SPEED_SUPER;
	warm = drv_xhci_port_reset_kind(portsc) == DRV_XHCI_PORT_RESET_WARM;
	warm_done = warm;

	/* Resets the port. */
	error = xhci_root_port_reset_attempt(c, port, warm, warm || super, &portsc);

	/* A SuperSpeed hot reset that did not end well is followed by one warm reset. */
	if (error == ETIMEDOUT && drv_xhci_port_reset_try_warm(super, warm_done, portsc)) {
		kern_logf("xhci: port %u hot reset failed portsc=%08x; trying a warm reset\n", port, portsc);

		/* The changes the hot reset left must not read as the warm reset's end. */
		xhci_port_changes_ack(c, index, portsc);
		error = xhci_root_port_reset_attempt(c, port, 1, 1, &portsc);
	}

	/* A reset that timed out is reported. */
	if (error == ETIMEDOUT)
		kern_logf("xhci: port %u reset timed out portsc=%08x\n", port, portsc);

	/* Reports the result. */
	return error;
}

/* Gives the scratchpad pages back to the allocator. */
static void
xhci_scratchpads_free(
	struct xhci_controller *c)
{
	unsigned i;

	/* Classifies the current input character. */
	if (c->scratchpads) {
		/* Process each remaining element. */
		for (i = 0; i < c->scratchpad_count; i++) {
			/* Classifies the current input character. */
			if (c->scratchpads[i].address) {
				drv_dma_free_coherent(c->hcd.dma,
						      &c->scratchpads[i]);
			}
		}

		kern_free(c->scratchpads);
		c->scratchpads = NULL;
	}

	/* Classifies the current input character. */
	if (c->scratchpad_array.address)
		drv_dma_free_coherent(c->hcd.dma, &c->scratchpad_array);
}

/* Takes the scratchpad pages the controller demands. */
static int
xhci_scratchpads_alloc(
	struct xhci_controller *c)
{
	uint64_t *array;
	unsigned i;
	int e;

	/* Classifies the current input character. */
	if (!c->scratchpad_count)
		return 0;
	c->scratchpads =
		kern_malloc(sizeof(*c->scratchpads) * c->scratchpad_count);

	/* Classifies the current input character. */
	if (!c->scratchpads)
		return ENOMEM;
	kern_memset(c->scratchpads, 0,
	       sizeof(*c->scratchpads) * c->scratchpad_count);

	/* Handles the e condition. */
	e = drv_dma_alloc_coherent(
		c->hcd.dma, (size_t)c->scratchpad_count * sizeof(uint64_t), 64U,
		&c->scratchpad_array);
	if (e)
		goto fail;
	kern_memset(c->scratchpad_array.address, 0, c->scratchpad_array.size);
	array = c->scratchpad_array.address;
	/* Process each remaining element. */
	for (i = 0; i < c->scratchpad_count; i++) {
		/* Handles the e condition. */
		e = drv_dma_alloc_coherent(c->hcd.dma, 4096U, 4096U,
					   &c->scratchpads[i]);
		if (e)
			goto fail;
		array[i] = c->scratchpads[i].device_address;
	}

	((uint64_t *)c->dcbaa.address)[0] = c->scratchpad_array.device_address;

	/* Succeeded. */
	return 0;
fail:
	xhci_scratchpads_free(c);

	/* Returns the computed result. */
	return e;
}

/* Completes every outstanding request with a cancellation. */
static void
xhci_controller_drain_requests(
	struct xhci_controller *c)
{
	struct xhci_device *device;
	struct xhci_request *request;
	struct drv_usb_urb *urb;
	unsigned dci;
	unsigned long irq;

	/* The isochronous FIFOs first, retained ones included. */
	xhci_isoch_drain_controller(c);

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		device = NULL;
		request = NULL;
		urb = NULL;
		irq = spin_lock_irqsave(&c->active_lock);
		/* Process each linked entry. */
		for (device = c->devices; device != NULL;
		     device = device->next) {
			/* Process each element required by the operation. */
			for (dci = 1; dci < 32U; dci++) {
				/* Handles the request availability. */
				request = device->endpoints[dci].active;
				if (request != NULL)
					break;
			}

			/* Handles the request availability. */
			if (request != NULL)
				break;
		}

		/* Handles the request availability. */
		if (request == NULL) {
			spin_unlock_irqrestore(&c->active_lock, irq);

			/* Returns the computed result. */
			return;
		}

		/* Checks the xhci request unlink locked result. */
		if (!c->dma_quiesced || request->device != device ||
		    request->endpoint != &device->endpoints[dci] ||
		    device->endpoints[dci].recovering ||
		    !xhci_request_unlink_locked(c, request))
			__builtin_trap();

		/* Checks the atomic raw fetch add relaxed result. */
		if (device->completions_busy == UINT_MAX ||
		    atomic_raw_fetch_add_relaxed(&c->completion_busy, 1U) ==
			    UINT_MAX)
			__builtin_trap();
		device->completions_busy++;
		urb = request->urb;
		spin_unlock_irqrestore(&c->active_lock, irq);

		drv_usb_urb_set_hcd_data(urb, NULL);
		xhci_request_release(c, request);

		/*
		 * Terminal publication and callbacks must not run under
		 * active_lock.
		 */
		drv_usb_hcd_complete(&c->hcd, urb, DRV_USB_URB_DISCONNECTED, 0);

		/* Handles the device condition. */
		irq = spin_lock_irqsave(&c->active_lock);
		if (device->completions_busy == 0)
			__builtin_trap();
		device->completions_busy--;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Checks the atomic raw fetch add release result. */
		if (atomic_raw_fetch_add_release(&c->completion_busy,
						 (unsigned)-1) == 0)
			__builtin_trap();
	}
}

/* Closes the submission gate and waits for what is inside it. */
static int
xhci_submission_quiesce(
	struct xhci_controller *c)
{
	uint64_t started = clock_ticks();
	unsigned active, completion, command, operations, recovery;
	unsigned submissions;
	unsigned long irq;

	irq = spin_lock_irqsave(&c->active_lock);

	c->controller_stopping = 1U;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		irq = spin_lock_irqsave(&c->active_lock);
		recovery = c->endpoint_recoveries_busy;
		operations = c->operations_busy;
		submissions = c->submissions_busy;
		active = c->active_count;
		spin_unlock_irqrestore(&c->active_lock, irq);
		completion = atomic_raw_load_acquire(&c->completion_busy);

		/* Handles the recovery condition. */
		command = atomic_raw_load_acquire(&c->command_busy);
		if (!recovery && !operations && !submissions && !completion &&
		    !command) {
			/* Succeeded. */
			return 0;
		}

		/* Checks the sched ticks result. */
		if (clock_ticks() - started >=
		    kern_ms_to_ticks(XHCI_WAIT_MS)) {
			kern_logf("xhci: controller operation barrier timed "
				   "out (operations=%u submit=%u recovery=%u "
				   "completion=%u command=%u active=%u); "
				   "retaining all DMA\n",
				   operations, submissions, recovery,
				   completion, command, active);

			/* Failed. */
			return EBUSY;
		}

		kern_thread_yield();
	}
}

/* Waits for the interrupt handler to leave. */
static int
xhci_irq_quiesce(
	struct xhci_controller *c)
{
	uint64_t started = clock_ticks();

	/* Continue while the operation condition remains true. */
	while (atomic_raw_load_acquire(&c->irq_busy) != 0) {
		/* Checks the sched ticks result. */
		if (clock_ticks() - started >=
		    kern_ms_to_ticks(XHCI_WAIT_MS)) {
			kern_logf("xhci: IRQ completion barrier timed out; "
				   "retaining all DMA\n");

			/* Failed. */
			return EIO;
		}

		kern_thread_yield();
	}

	/* Succeeded. */
	return 0;
}

/* Takes the interrupt handler out of service. */
static int
xhci_irq_disestablish(
	struct xhci_controller *c)
{
	int function_result;
	uint64_t started = clock_ticks();
	int error;

	/* Handles the irq cookie availability. */
	if (c->irq_cookie == NULL) {
		/* Obtains the xhci irq quiesce result. */
		function_result = xhci_irq_quiesce(c);

		/* Returns the computed result. */
		return function_result;
	}

	/*
	 * The checked PCI path masks the source before reporting EBUSY.  That
	 * closes the i386 INTx arrival window while the already-entered handler
	 * drains; only a successful retry owns and frees the cookie.
	 */
	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Checks the operation status. */
		error = drv_pci_device_disestablish_irq_checked(c->pci,
								c->irq_cookie);
		if (error != EBUSY)
			break;

		/* Checks the sched ticks result. */
		if (clock_ticks() - started >=
		    kern_ms_to_ticks(XHCI_WAIT_MS)) {
			kern_logf("xhci: IRQ removal barrier timed out; "
				   "retaining all DMA\n");

			/* Failed. */
			return EBUSY;
		}

		kern_thread_yield();
	}

	/* Checks the operation status. */
	if (error != 0) {
		kern_logf("xhci: checked IRQ disestablish failed (%d); "
			   "retaining all DMA\n",
			   error);

		/* Failed. */
		return error;
	}

	c->irq_cookie = NULL;

	/* Obtains the xhci irq quiesce result. */
	function_result = xhci_irq_quiesce(c);

	/* Returns the computed result. */
	return function_result;
}

/* Brings the controller to a stop that nothing is running under. */
static int
xhci_quiesce(
	struct drv_usb_hcd *h)
{
	struct xhci_controller *c = hcd_controller(h);
	int barrier_error, halt_error, master_error;
	uint32_t command;

	/* Classifies the current input character. */
	if (c->dma_quiesced)
		return 0;

	/* Checks the operation status. */
	barrier_error = xhci_submission_quiesce(c);
	if (barrier_error != 0)
		return barrier_error;

	/* The isochronous worker stops before the DMA is declared quiesced. */
	xhci_isoch_worker_stop(c);

	/* Turns the interrupter off for good and discards a pending interrupt. */
	event_lock(c);
	c->interrupter_enabled = 0U;
	xhci_interrupter_write_locked(c, 1U);
	event_unlock(c);
	command = rd32(c->operational, XHCI_USBCMD);
	wr32(c->operational, XHCI_USBCMD,
	     command & ~(XHCI_CMD_RUN | XHCI_CMD_INTE));
	halt_error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_HALTED,
			       XHCI_STS_HALTED);

	/* Checks the operation status. */
	master_error = xhci_bus_master_disable(c);
	if (halt_error != 0) {
		kern_logf("xhci: stop did not reach HCHalted (halt=%d "
			   "master=%d); retaining DMA/IRQ state\n",
			   halt_error, master_error);

		/* Returns the computed result. */
		return halt_error;
	}

	/* Checks the operation status. */
	if (master_error != 0) {
		kern_logf("xhci: bus-master disable failed; retaining DMA/IRQ "
			   "state\n");

		/* Returns the computed result. */
		return master_error;
	}

	/* Checks the operation status. */
	barrier_error = xhci_irq_disestablish(c);
	if (barrier_error != 0)
		return barrier_error;

	/*
	 * Only this point proves that no controller actor can reach a request.
	 * Retained endpoint owners may now be detached and terminally
	 * published.
	 */
	c->dma_quiesced = 1U;
	xhci_controller_drain_requests(c);

	/* Succeeded. */
	return 0;
}

/* Gives every resource the controller held back. */
static int
xhci_release_resources(
	struct drv_usb_hcd *h)
{
	struct xhci_controller *c = hcd_controller(h);
	struct drv_dma_buffer transfer_reserve;
	unsigned resources_safe;
	unsigned long irq;

	/* Classifies the current input character. */
	if (!c->dma_quiesced) {
		kern_logf("xhci: refusing to release DMA before HCHalted\n");

		/* Failed. */
		return EBUSY;
	}

	kern_memset(&transfer_reserve, 0, sizeof(transfer_reserve));
	irq = spin_lock_irqsave(&c->active_lock);

	/* Handles the resources safe condition. */
	resources_safe = c->controller_stopping && c->active_count == 0 &&
			 !c->transfer_reserve_busy && !c->operations_busy &&
			 !c->submissions_busy && !c->endpoint_recoveries_busy &&
			 !c->completion_dispatch_busy &&
			 c->completion_head == NULL &&
			 c->completion_tail == NULL &&
			 atomic_raw_load_acquire(&c->completion_busy) == 0 &&
			 atomic_raw_load_acquire(&c->command_busy) == 0 &&
			 atomic_raw_load_acquire(&c->irq_busy) == 0;
	if (resources_safe) {
		transfer_reserve = c->transfer_reserve;
		kern_memset(&c->transfer_reserve, 0, sizeof(c->transfer_reserve));
	}

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Handles the resources safe condition. */
	if (!resources_safe) {
		kern_logf("xhci: controller resources are still owned; "
			   "retaining all DMA\n");

		/* Failed. */
		return EBUSY;
	}

	/* Handles the address availability. */
	if (transfer_reserve.address != NULL)
		drv_dma_free_coherent(h->dma, &transfer_reserve);
	xhci_scratchpads_free(c);

	/* Classifies the current input character. */
	if (c->erst_memory.address)
		drv_dma_free_coherent(h->dma, &c->erst_memory);

	/* Classifies the current input character. */
	if (c->event_memory.address)
		drv_dma_free_coherent(h->dma, &c->event_memory);

	/* Classifies the current input character. */
	if (c->command.dma.address)
		ring_free(c, &c->command);

	/* Classifies the current input character. */
	if (c->dcbaa.address)
		drv_dma_free_coherent(h->dma, &c->dcbaa);
	kern_memset(&c->command_memory, 0, sizeof(c->command_memory));
	c->events = NULL;

	/* Succeeded. */
	return 0;
}

/* Stops the controller. */
static void
xhci_stop(
	struct drv_usb_hcd *h)
{
	struct xhci_controller *c = hcd_controller(h);
	int error;

	/* Checks the operation status. */
	error = xhci_release_resources(h);
	if (error != 0)
		xhci_mark_quarantined(c);
}

/* Stops the controller and reports whether it stopped. */
static int
xhci_stop_checked(
	struct drv_usb_hcd *h)
{
	int function_result;
	int error;

	/* Checks the operation status. */
	error = xhci_quiesce(h);
	if (error != 0)
		return error;

	/* Obtains the xhci release resources result. */
	function_result = xhci_release_resources(h);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Takes the controller's interrupt, trying MSI-X, then MSI, then INTx, when
 * the controller is reset and its event ring programmed but the interrupter
 * not yet enabled.  The vector and the handler come before IMAN.IE: a
 * controller may tie a message vector to the interrupter only when IE is
 * written with message interrupts already on (QEMU's xHCI does, and sends
 * none otherwise), and an event raised before them would go out as INTx.
 * After the reset nothing stale is pending for the handler, which also
 * covers the Intel DWC3 cores' level-triggered INTx.  A stop gives the
 * handler back; the next start takes it again with the same allocation.
 */
static int
xhci_irq_setup(
	struct xhci_controller *c)
{
	static const struct {
		unsigned flag;
		const char *name;
	} modes[] = {
		{ DRV_PCI_IRQ_ALLOW_MSIX, "MSI-X" },
		{ DRV_PCI_IRQ_ALLOW_MSI, "MSI" },
		{ DRV_PCI_IRQ_ALLOW_INTX, "INTx" },
	};
	unsigned count, index;
	int e;

	/* Handles the irq cookie availability. */
	if (c->irq_cookie != NULL)
		return 0;

	e = ENODEV;
	for (index = 0; index < sizeof(modes) / sizeof(modes[0]); index++) {
		/* A restart keeps the vector it had. */
		if (!c->irq_allocated) {
			if (drv_pci_device_allocate_irqs(c->pci, modes[index].flag,
							 1, 1, &c->irq,
							 &count) != 0)
				continue;
			c->irq_allocated = 1;
		}
		if (c->is_dwc3 && c->irq.type == DRV_PCI_IRQ_INTX) {
			e = kern_irq_set_mode((int)c->irq.vector,
					      KERN_IRQ_TRIGGER_LEVEL,
					      KERN_IRQ_POLARITY_HIGH);
			if (e != 0) {
				kern_logf("xhci: set dwc3 irq %u mode "
					   "level/active-high: %d\n",
					   c->irq.vector, e);
			} else {
				kern_logf_debug(KERN_LOG_CLASS_USB,
						"xhci: set dwc3 irq %u mode "
						"level/active-high: %d\n",
						c->irq.vector, e);
			}
		}
		e = drv_pci_device_establish_irq(c->pci, &c->irq, xhci_irq, c,
						 "xhci", &c->irq_cookie);
		if (e == 0) {
			kern_logf_debug(KERN_LOG_CLASS_USB,
					"xhci: using %s vector %u\n",
					c->irq.type == DRV_PCI_IRQ_MSIX  ? "MSI-X"
					: c->irq.type == DRV_PCI_IRQ_MSI ? "MSI"
								  : "INTx",
					c->irq.vector);

			/* Succeeded. */
			return 0;
		}
		kern_logf("xhci: %s establish failed (%d), trying next IRQ "
			   "type\n",
			   modes[index].name, e);
		drv_pci_device_free_irqs(c->pci, &c->irq, 1);
		c->irq_allocated = 0;
	}

	/* Failed. */
	return e;
}

/* Brings the controller into service. */
static int
xhci_start(
	struct drv_usb_hcd *h)
{
	struct xhci_controller *c;
	struct xhci_erst *erst;
	const char *stage;
	unsigned long irq;
	uint32_t page_sizes;
	int e, stop_error;

	/* Waits until controller registers can accept the reset sequence. */
	c = hcd_controller(h);
	e = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_CNR, 0);
	if (e != 0)
		return e;
	wr32(c->operational, XHCI_USBCMD,
	     rd32(c->operational, XHCI_USBCMD) & ~XHCI_CMD_RUN);

	/* Requires stopped DMA before asserting controller reset. */
	e = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_HALTED,
		      XHCI_STS_HALTED);
	if (e != 0)
		return e;
	wr32(c->operational, XHCI_USBCMD, XHCI_CMD_RESET);

	/* Waits for reset completion before checking readiness again. */
	e = wait_bits(c->operational, XHCI_USBCMD, XHCI_CMD_RESET, 0);
	if (e != 0)
		return e;

	/* Requires ready registers after reset. */
	e = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_CNR, 0);
	if (e != 0)
		return e;

	/* Requires the 4 KiB page size used by the controller backing. */
	page_sizes = rd32(c->operational, XHCI_PAGESIZE);
	if ((page_sizes & 1U) == 0)
		return ENOTSUP;

	/* Starts only after all previous requests and completions are retired. */
	irq = spin_lock_irqsave(&c->active_lock);

	/* Refuses a restart while any software owner can still touch DMA. */
	if (c->active_count != 0 || c->transfer_reserve_busy ||
	    c->operations_busy || c->submissions_busy ||
	    c->endpoint_recoveries_busy || c->completion_dispatch_busy ||
	    c->completion_head != NULL || c->completion_tail != NULL ||
	    atomic_raw_load_acquire(&c->completion_busy) != 0 ||
	    atomic_raw_load_acquire(&c->command_busy) != 0 ||
	    atomic_raw_load_acquire(&c->irq_busy) != 0) {
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Failed. */
		return EBUSY;
	}

	c->controller_stopping = 0;
	c->dma_quiesced = 0;

	spin_unlock_irqrestore(&c->active_lock, irq);

	c->command_failed = 0;
	c->default_slot = 0;

	/* Allocates the device-context base address page. */
	stage = "DCBAA DMA";
	e = drv_dma_alloc_coherent(h->dma, 4096U, 64U, &c->dcbaa);
	if (e != 0)
		goto fail;
	kern_memset(c->dcbaa.address, 0, 4096U);

	/* Allocates the scratchpad pointer array and its backing pages. */
	stage = "scratchpad DMA";
	e = xhci_scratchpads_alloc(c);
	if (e != 0)
		goto fail;

	/* Allocates the command ring before programming its device address. */
	stage = "command ring DMA";
	e = ring_alloc(c, &c->command);
	if (e != 0)
		goto fail;
	c->command_memory = c->command.dma;

	/* Allocates the event ring shared with the controller. */
	stage = "event ring DMA";
	e = drv_dma_alloc_coherent(h->dma, 4096U, 64U, &c->event_memory);
	if (e != 0)
		goto fail;

	/* Allocates the event-ring segment table. */
	stage = "ERST DMA";
	e = drv_dma_alloc_coherent(h->dma, 4096U, 64U, &c->erst_memory);
	if (e != 0)
		goto fail;

	/* Reserves transfer storage before accepting USB requests. */
	stage = "transfer reserve DMA";
	e = drv_dma_alloc_coherent(
		h->dma,
		XHCI_TRANSFER_RESERVE_SIZE,
		XHCI_TRANSFER_RESERVE_SIZE,
		&c->transfer_reserve);
	if (e != 0)
		goto fail;
	kern_memset(c->event_memory.address, 0, 4096U);
	kern_memset(c->erst_memory.address, 0, 4096U);
	kern_memset(c->transfer_reserve.address, 0, c->transfer_reserve.size);
	c->events = c->event_memory.address;
	c->event_dequeue = 0;
	c->event_cycle = 1;
	erst = c->erst_memory.address;
	erst->address = c->event_memory.device_address;
	erst->size = XHCI_RING_TRBS;
	wr64(c->operational, XHCI_DCBAAP, c->dcbaa.device_address);
	wr64(c->operational, XHCI_CRCR, c->command.dma.device_address | 1U);
	wr32(c->runtime, 0x28U, 1);
	wr64(c->runtime, 0x30U, c->erst_memory.device_address);
	wr64(c->runtime, 0x38U, c->event_memory.device_address);
	wr32(c->runtime, 0x24U, KERN_XHCI_IMOD);

	/* The vector and its handler before the interrupter's enable. */
	stage = "IRQ establishment";
	e = xhci_irq_setup(c);
	if (e != 0)
		goto fail;
	c->interrupter_enabled = 1U;
	wr32(c->runtime, 0x20U, 2U);
	wr32(c->operational, XHCI_CONFIG, c->max_slots);
	wr32(c->operational, XHCI_USBSTS, 0xffffffffU);
	wr32(c->operational, XHCI_USBCMD, XHCI_CMD_RUN | XHCI_CMD_INTE);

	/* Waits for the controller to leave its halted state. */
	stage = "RUN transition";
	e = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_HALTED, 0);
	if (!e)
		return 0;
fail:
	/* Identifies the failing allocation or hardware transition before cleanup. */
	kern_logf("xhci: controller start failed at %s (%d)\n", stage, e);

	/* Stops hardware before freeing any backing allocated by this attempt. */
	stop_error = xhci_stop_checked(h);
	if (stop_error != 0)
		return stop_error;

	/* Reports the original start failure after confirmed DMA quiescence. */
	return e;
}

/* Takes a slot, refusing once the controller is quarantined. */
static int
xhci_guarded_device_enable(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_device_enable(h, u);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Addresses a device, refusing once quarantined. */
static int
xhci_guarded_set_address(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u,
	unsigned address)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_set_address(h, u, address);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Stops a device, refusing once quarantined. */
static int
xhci_guarded_device_quiesce(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_device_quiesce(h, u);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Gives a slot back, doing nothing once quarantined. */
static void
xhci_guarded_device_disable(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u)
{
	struct xhci_controller *c = hcd_controller(h);

	/* Checks the xhci operation enter result. */
	if (xhci_operation_enter(c) != 0)
		return;
	xhci_device_disable(h, u);
	xhci_operation_leave(c);
}

/* Cancels a transfer, refusing once quarantined. */
static int
xhci_guarded_urb_dequeue(
	struct drv_usb_hcd *h,
	struct drv_usb_urb *u)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_urb_dequeue(h, u);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Configures an endpoint, refusing once quarantined. */
static int
xhci_guarded_endpoint_enable(
	struct drv_usb_hcd *h,
	struct drv_usb_endpoint *endpoint)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_endpoint_enable(h, endpoint);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Resets an endpoint, refusing once quarantined. */
static int
xhci_guarded_endpoint_reset(
	struct drv_usb_hcd *h,
	struct drv_usb_endpoint *endpoint)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_endpoint_reset(h, endpoint);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Unconfigures an endpoint, refusing once quarantined. */
static int
xhci_guarded_endpoint_disable(
	struct drv_usb_hcd *h,
	struct drv_usb_endpoint *endpoint)
{
	struct xhci_controller *c = hcd_controller(h);
	int error;

	/* Checks the operation status. */
	error = xhci_operation_enter(c);
	if (error != 0)
		return error;
	error = xhci_endpoint_disable(h, endpoint);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the frame number, or zero once quarantined. */
static uint32_t
xhci_guarded_frame(
	struct drv_usb_hcd *h)
{
	struct xhci_controller *c = hcd_controller(h);
	uint32_t frame;

	/* Checks the xhci operation enter result. */
	if (xhci_operation_enter(c) != 0)
		return 0;
	frame = xhci_frame(h);
	xhci_operation_leave(c);

	/* Returns the computed result. */
	return frame;
}

/*
 * Reports the address a device answers to on the bus.  The controller chose
 * it when it ran Address Device, so it is read from the slot context the
 * controller owns, not taken from the number the USB core gave the device.
 */
static int
xhci_device_bus_address(
	struct drv_usb_hcd *h,
	struct drv_usb_device *u,
	unsigned *address)
{
	struct xhci_controller *c = hcd_controller(h);
	struct xhci_device *d = xhci_usb_device(u);
	volatile uint32_t *slot_context;
	uint32_t word3;
	int error;

	/* A device without a live slot has no address to report. */
	if (d == NULL || d->slot == 0 || d->quiescing ||
	    d->output_context.address == NULL)
		return ENODEV;
	error = xhci_operation_enter(c);
	if (error != 0)
		return error;

	/* The slot context is the first context of the output device context. */
	slot_context = (volatile uint32_t *)d->output_context.address;
	kern_io_read_barrier();
	word3 = slot_context[3];
	xhci_operation_leave(c);

	/* A slot that holds no address yet cannot be named to a hub. */
	if (!drv_xhci_slot_usb_address(word3, address))
		return ENODEV;

	/* Succeeded. */
	return 0;
}

/* Reports root port changes, refusing once quarantined. */
static int
xhci_guarded_root_status(
	struct drv_usb_hcd *h,
	void *buffer,
	size_t length,
	size_t *actual)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_root_status(h, buffer, length, actual);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Serves a hub request, refusing once quarantined. */
static int
xhci_guarded_root_control(
	struct drv_usb_hcd *h,
	const struct drv_usb_control_request *request,
	void *buffer,
	size_t length,
	size_t *actual)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_root_control(h, request, buffer, length, actual);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Resets a root port, refusing once quarantined. */
static int
xhci_guarded_root_port_reset(
	struct drv_usb_hcd *h,
	unsigned port)
{
	struct xhci_controller *c = hcd_controller(h);
	int error = xhci_operation_enter(c);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	error = xhci_root_port_reset(h, port);
	xhci_operation_leave(c);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Makes a root port report its connection as changed (1-based port), so the
 * USB core takes the device on it away and enumerates it again.  It sets the
 * forced change of the port and wakes the port worker; it holds a spinlock
 * only, so any context may call it.
 */
static int
xhci_root_port_relink(
	struct drv_usb_hcd *h,
	unsigned port)
{
	struct xhci_controller *c = hcd_controller(h);
	unsigned long irq;

	/* A port the controller does not have, or the bitmap does not hold. */
	if (port == 0U || port > c->ports || port > 256U)
		return EINVAL;

	/* The change the status of the port reports until the core clears the connection change. */
	irq = spin_lock_irqsave(&c->active_lock);
	c->forced_port_change[(port - 1U) / 8U] |=
	    (uint8_t)(1U << ((port - 1U) % 8U));
	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Wakes the port worker to look at it. */
	port_change_defer(c);

	/* Succeeded. */
	return 0;
}

/*
 * Configures Synopsys DWC3 dual-role core into xHCI host mode.
 */
static int
xhci_dwc3_init_host(
	struct xhci_controller *c)
{
	uint32_t snpsid;
	uint32_t gctl;
	uint32_t phy2;
	uint32_t pipe3;
	unsigned cur_mode;

	if (c->mapping.address == NULL || c->mapping.size < 0xc300U)
		return EINVAL;

	snpsid = rd32(c->mapping.address, DWC3_GSNPSID);
	gctl = rd32(c->mapping.address, DWC3_GCTL);
	cur_mode = (gctl >> 12) & 3U;

	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: DWC3 core GSNPSID=%08x GCTL=%08x (mode=%u)\n",
			snpsid, gctl, cur_mode);

	if ((snpsid & DWC3_GSNPSID_MASK) != DWC3_SYNOPSYS_ID) {
		kern_logf("xhci: not a DWC3 core (SNPSID=%08x)\n", snpsid);
		return ENODEV;
	}

	if (cur_mode != DWC3_GCTL_PRTCAP_HOST) {
		/* Switch port capability to Host mode and issue core soft reset */
		gctl &= ~DWC3_GCTL_PRTCAPDIR(DWC3_GCTL_PRTCAP_OTG);
		gctl |= DWC3_GCTL_PRTCAPDIR(DWC3_GCTL_PRTCAP_HOST);
		gctl |= DWC3_GCTL_CORESOFTRESET;
		wr32(c->mapping.address, DWC3_GCTL, gctl);

		xhci_sleep_ms(50U);

		gctl = rd32(c->mapping.address, DWC3_GCTL);
		gctl &= ~DWC3_GCTL_CORESOFTRESET;
		wr32(c->mapping.address, DWC3_GCTL, gctl);

		xhci_sleep_ms(20U);
	}

	/* Disable SusPhy quirks on USB2 PHY and USB3 PIPE */
	if (c->mapping.size >= DWC3_GUSB2PHYCFG0 + 4U) {
		phy2 = rd32(c->mapping.address, DWC3_GUSB2PHYCFG0);
		phy2 &= ~DWC3_GUSB2PHYCFG_SUSPHY;
		wr32(c->mapping.address, DWC3_GUSB2PHYCFG0, phy2);
	}
	if (c->mapping.size >= DWC3_GUSB3PIPECTL0 + 4U) {
		pipe3 = rd32(c->mapping.address, DWC3_GUSB3PIPECTL0);
		pipe3 &= ~DWC3_GUSB3PIPECTL_SUSPHY;
		wr32(c->mapping.address, DWC3_GUSB3PIPECTL0, pipe3);
	}

	/* Disable global event generation */
	if (c->mapping.size >= DWC3_GEVTEN + 4U) {
		wr32(c->mapping.address, DWC3_GEVTEN, 0);
	}

	/* Stop device controller if active */
	if (c->mapping.size >= DWC3_DCTL + 4U) {
		uint32_t dctl = rd32(c->mapping.address, DWC3_DCTL);
		wr32(c->mapping.address, DWC3_DCTL, dctl & ~DWC3_DCTL_RUN_STOP);
	}

	/* Disable all device logical endpoints */
	if (c->mapping.size >= DWC3_DALEPENA + 4U) {
		wr32(c->mapping.address, DWC3_DALEPENA, 0);
	}

	/* Disable all device mode event interrupts */
	if (c->mapping.size >= DWC3_DEVTEN + 4U) {
		wr32(c->mapping.address, DWC3_DEVTEN, 0);
	}

	/* Disable all OTG mode event interrupts and clear pending */
	if (c->mapping.size >= DWC3_OEVTEN + 4U) {
		wr32(c->mapping.address, DWC3_OEVTEN, 0);
	}
	if (c->mapping.size >= DWC3_OEVT + 4U) {
		wr32(c->mapping.address, DWC3_OEVT, 0xffffffffU);
	}

	/* Mask global event buffer interrupts and clear event count */
	if (c->mapping.size >= DWC3_GEVNTSIZ0 + 4U) {
		uint32_t evntsiz = rd32(c->mapping.address, DWC3_GEVNTSIZ0);
		wr32(c->mapping.address, DWC3_GEVNTSIZ0, evntsiz | DWC3_GEVNTSIZ_INTMASK);
	}
	if (c->mapping.size >= DWC3_GEVNTCNT0 + 4U) {
		uint32_t evntcnt = rd32(c->mapping.address, DWC3_GEVNTCNT0);
		if (evntcnt > 0)
			wr32(c->mapping.address, DWC3_GEVNTCNT0, evntcnt);
	}

	gctl = rd32(c->mapping.address, DWC3_GCTL);
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: DWC3 host mode active: GCTL=%08x (mode=%u)\n",
			gctl, (gctl >> 12) & 3U);

	return 0;
}

/* Brings up a controller the PCI bus has just matched. */
static int
xhci_attach(
	struct drv_pci_device *d,
	const struct drv_pci_id *id)
{
	int unregister_error;
	struct xhci_controller *c;
	struct drv_xhci_capability_snapshot snapshot;
	struct drv_pci_address address;
	struct drv_pci_bar mapped_bar;
	const char *stage = "allocation";
	uint32_t first, reasons, doorbell_offset, runtime_offset;
	uint32_t original_low, original_high, mapped_low, mapped_high;
	uint16_t command_before = 0xffffU, command_mapped, command_after;
	uint16_t vendor, product;
	const char *irq_type;
	unsigned dma_bits;
	int cleanup_error, e;

	(void)id;

	/* Classifies the current input character. */
	c = kern_malloc(sizeof(*c));
	if (!c)
		return ENOMEM;
	kern_memset(c, 0, sizeof(*c));
	c->dma_quiesced = 1;
	spin_init(&c->active_lock, LOCK_RANK_DEVICE, "xHCI active request");
	spin_init(&c->port_lock, LOCK_RANK_DEVICE, "xHCI port worker");
	waitq_init(&c->port_waitq, "xHCI port worker");
	spin_init(&c->isoch_lock, LOCK_RANK_DEVICE, "xHCI isochronous worker");
	waitq_init(&c->isoch_waitq, "xHCI isochronous worker");
	c->pci = d;
	xhci_pci_identity(d);
	drv_pci_device_address(d, &address);
	(void)drv_pci_device_set_power_state(d, DRV_PCI_D0);
	stage = "BAR claim";

	/* Handles the e condition. */
	e = drv_pci_device_claim_bar(d, 0);
	if (e != 0)
		goto fail;
	c->bar_claimed = 1;
	stage = "BAR inspection";

	/* Handles the e condition. */
	e = drv_pci_device_bar(d, 0, &c->original_bar);
	if (e != 0)
		goto fail;
	c->original_bar_valid = 1;
	xhci_bar_raw(d, c->original_bar.type, &original_low, &original_high);
	stage = "PCI command save";

	/* Handles the e condition. */
	e = drv_pci_device_config_read16(d, XHCI_PCI_COMMAND, &command_before);
	if (e != 0)
		goto fail;

	/* Handles the e condition. */
	e = drv_pci_device_save_enable_state(d, &c->pci_enable_state);
	if (e != 0)
		goto fail;
	c->pci_state_saved = 1;
	stage = "BAR map";

	/* Handles the e condition. */
	e = drv_pci_device_map_bar(d, 0,
				   DRV_PCI_MAP_READ | DRV_PCI_MAP_WRITE |
					   DRV_PCI_MAP_NOCACHE,
				   &c->mapping);
	if (e != 0)
		goto fail;
	c->bar_mapped = 1;
	stage = "BAR readback";

	/* Checks the drv pci device bar result. */
	if (drv_pci_device_bar(d, 0, &mapped_bar) != 0 ||
	    (mapped_bar.type != DRV_PCI_BAR_MEMORY32 &&
	     mapped_bar.type != DRV_PCI_BAR_MEMORY64) ||
	    c->mapping.address == NULL || c->mapping.size == 0 ||
	    c->mapping.size > mapped_bar.size) {
		e = EIO;
		goto fail;
	}

	xhci_bar_raw(d, mapped_bar.type, &mapped_low, &mapped_high);
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: pci %04x:%02x:%02x.%u BAR0 type=%u size=%08x:%08x "
			"original=%08x:%08x/%08x:%08x final=%08x:%08x/%08x:%08x "
			"mapped=%u\n",
			address.segment, address.bus, address.device,
			address.function,
			mapped_bar.type == DRV_PCI_BAR_MEMORY64 ? 64U : 32U,
			(uint32_t)(mapped_bar.size >> 32), (uint32_t)mapped_bar.size,
			(uint32_t)(c->original_bar.bus_address >> 32),
			(uint32_t)c->original_bar.bus_address, original_high,
			original_low, (uint32_t)(mapped_bar.bus_address >> 32),
			(uint32_t)mapped_bar.bus_address, mapped_high, mapped_low,
			(unsigned)c->mapping.size);

	/* Checks the drv xhci bar readback matches result. */
	if (!drv_xhci_bar_readback_matches(mapped_bar.bus_address,
					   mapped_bar.type ==
						   DRV_PCI_BAR_MEMORY64,
					   mapped_low, mapped_high)) {
		e = EIO;
		goto fail;
	}

	/* Checks the drv pci device config read16 result. */
	if (drv_pci_device_config_read16(d, XHCI_PCI_COMMAND,
					 &command_mapped) != 0 ||
	    (command_mapped & 7U) != (command_before & 7U)) {
		e = EIO;
		stage = "BAR command restore";
		goto fail;
	}

	/*
	 * Mapping a BAR does not require device decode.  Capability MMIO does.
	 */
	stage = "PCI memory enable";

	/* Checks the drv pci device set bus master result. */
	if ((e = drv_pci_device_set_bus_master(d, false)) != 0 ||
	    (e = drv_pci_device_enable_memory(d)) != 0 ||
	    (e = drv_pci_device_config_read16(d, XHCI_PCI_COMMAND,
					      &command_after)) != 0)
		goto fail;
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: pci %04x:%02x:%02x.%u command=%04x->%04x (MEM on, "
			"MASTER off)\n",
			address.segment, address.bus, address.device,
			address.function, command_before, command_after);

	/* Handles the command after condition. */
	if ((command_after & XHCI_PCI_COMMAND_MEMORY) == 0 ||
	    (command_after & XHCI_PCI_COMMAND_MASTER) != 0) {
		e = EIO;
		goto fail;
	}

	kern_io_barrier();

	vendor = drv_pci_device_vendor(d);
	product = drv_pci_device_product(d);

	/* Marks a controller whose retry of a Transaction Error is not relied on. */
	c->no_soft_retry = (unsigned)drv_xhci_no_soft_retry(vendor, product);
	if (vendor == PCI_VENDOR_INTEL &&
	    (product == PCI_DEVICE_INTEL_MRFLD_USB ||
	     product == PCI_DEVICE_INTEL_MRFLD_USB2 ||
	     product == PCI_DEVICE_INTEL_BYT_USB ||
	     product == PCI_DEVICE_INTEL_BSW_USB)) {
		/*
		 * Only these Intel parts need their DWC3 core put into host
		 * mode here.  Other DWC3 cores reached as xHCI (the RP1 of the
		 * Raspberry Pi 5) are set up by their platform code, and their
		 * interrupt lines are not level-triggered INTx.
		 */
		c->is_dwc3 = 1;
	}

	if (c->is_dwc3) {
		stage = "DWC3 host init";
		e = xhci_dwc3_init_host(c);
		if (e != 0)
			goto fail;
	}

	c->capability = c->mapping.address;
	kern_memset(&snapshot, 0, sizeof(snapshot));
	snapshot.mapping_size = c->mapping.size;

	/* Classifies the current input character. */
	if (c->mapping.size >= 0x1cU) {
		first = rd32(c->capability, 0);
		snapshot.capability_length = first & 0xffU;
		snapshot.version = first >> 16;
		snapshot.structural_parameters1 = rd32(c->capability, 4);
		snapshot.structural_parameters2 = rd32(c->capability, 8);
		snapshot.capability_parameters1 = rd32(c->capability, 0x10U);
		snapshot.doorbell_offset_raw = rd32(c->capability, 0x14U);
		snapshot.runtime_offset_raw = rd32(c->capability, 0x18U);
	}

	reasons = drv_xhci_capability_validate(&snapshot);
	if (reasons != 0) {
		kern_logf("xhci: pci %04x:%02x:%02x.%u caps len=%02x version=%04x "
			   "hcs1=%08x hcs2=%08x hcc1=%08x dboff=%08x rtsoff=%08x "
			   "reject=%08x:%s\n",
			   address.segment, address.bus, address.device,
			   address.function, snapshot.capability_length,
			   snapshot.version, snapshot.structural_parameters1,
			   snapshot.structural_parameters2,
			   snapshot.capability_parameters1,
			   snapshot.doorbell_offset_raw, snapshot.runtime_offset_raw,
			   reasons, drv_xhci_capability_reason_name(reasons));
	} else {
		kern_logf_debug(KERN_LOG_CLASS_USB,
				"xhci: pci %04x:%02x:%02x.%u caps len=%02x version=%04x "
				"hcs1=%08x hcs2=%08x hcc1=%08x dboff=%08x rtsoff=%08x "
				"reject=%08x:%s\n",
				address.segment, address.bus, address.device,
				address.function, snapshot.capability_length,
				snapshot.version, snapshot.structural_parameters1,
				snapshot.structural_parameters2,
				snapshot.capability_parameters1,
				snapshot.doorbell_offset_raw, snapshot.runtime_offset_raw,
				reasons, drv_xhci_capability_reason_name(reasons));
	}

	/* Handles the reasons condition. */
	if (reasons != 0) {
		e = ENODEV;
		stage = "capabilities";
		goto fail;
	}

	doorbell_offset = snapshot.doorbell_offset_raw & ~3U;
	runtime_offset = snapshot.runtime_offset_raw & ~31U;
	c->max_slots = snapshot.structural_parameters1 & 0xffU;
	c->version = snapshot.version;
	c->ports = (snapshot.structural_parameters1 >> 24) & 0xffU;
	c->context_size =
		(snapshot.capability_parameters1 & (1U << 2)) ? 64U : 32U;
	c->scratchpad_count =
		drv_xhci_scratchpad_count(snapshot.structural_parameters2);
	c->operational = c->capability + snapshot.capability_length;
	c->runtime = c->capability + runtime_offset;
	c->doorbells = c->capability + doorbell_offset;

	/* Declares the DMA width the controller drives: 64 bits when it has AC64, 32 otherwise. */
	dma_bits = 32U;
	if ((snapshot.capability_parameters1 & DRV_XHCI_HCC1_AC64) != 0U)
		dma_bits = 64U;
	stage = "DMA width";
	e = drv_pci_device_set_dma_bits(d, dma_bits);
	if (e != 0)
		goto fail;

	c->hcd.name = "xHCI";
	c->hcd.ops = &xhci_ops;
	c->hcd.dma = drv_pci_device_dma(d);
	c->hcd.root_port_count = c->ports;
	c->hcd.capabilities = DRV_USB_HCD_CAP_CONCURRENT_URBS |
			      DRV_USB_HCD_CAP_TRANSFER_RESERVE |
			      DRV_USB_HCD_CAP_SHARED_STAGING |
			      DRV_USB_HCD_CAP_QUEUED_BULK;
	if (((rd32(c->capability, 0x10U) >> 12) & 15U) != 0)
		c->hcd.capabilities |= DRV_USB_HCD_CAP_BULK_STREAMS;
	c->hcd.private_data[0] = (uintptr_t)c;

	/* Checks the ownership result. */
	stage = "ownership";
	if ((e = ownership(c)) != 0)
		goto fail;

	/* Checks the drv pci device set bus master result. */
	stage = "PCI bus master";
	if ((e = drv_pci_device_set_bus_master(d, true)) != 0)
		goto fail;

	/* Registers and starts the controller, which also takes its interrupt. */
	stage = "controller start";
	if ((e = drv_usb_hcd_register(&c->hcd, &c->bus)) != 0)
		goto fail;
	c->hcd_registered = 1;

	stage = "port worker";

	/* Checks the xhci worker start result. */
	if ((e = xhci_worker_start(c)) != 0) {
		/* Checks the operation status. */
		unregister_error = drv_usb_hcd_unregister(&c->hcd);
		if (unregister_error != 0) {
			e = unregister_error;
			goto fail;
		}

		c->hcd_registered = 0;
		goto fail;
	}

	drv_pci_device_set_driver_data(d, c);
	c->next = controllers;
	controllers = c;
	irq_type = c->irq.type == DRV_PCI_IRQ_MSI    ? "MSI"
		   : c->irq.type == DRV_PCI_IRQ_MSIX ? "MSI-X"
						     : "INTx";
	kern_logf("xhci: PCI controller, version=%x ports=%u slots=%u irq=%u "
		   "%s\n",
		   snapshot.version, c->ports, c->max_slots, c->irq.vector,
		   irq_type);

	/* Succeeded. */
	return 0;
fail:

	/* Classifies the current input character. */
	if (c->hcd_registered || !c->dma_quiesced) {
		xhci_quarantine(c, stage, e);

		/* Succeeded. */
		return 0;
	}

	/* Handles the irq cookie availability. */
	if (c->irq_cookie != NULL) {
		/* Checks the operation status. */
		cleanup_error = xhci_irq_disestablish(c);
		if (cleanup_error != 0) {
			xhci_quarantine(c, "IRQ disestablish", cleanup_error);

			/* Succeeded. */
			return 0;
		}
	}

	/* Classifies the current input character. */
	if (c->irq_allocated) {
		drv_pci_device_free_irqs(d, &c->irq, 1);
		c->irq_allocated = 0;
	}

	/* Checks the operation status. */
	cleanup_error = xhci_pci_release(c);
	if (cleanup_error != 0) {
		kern_logf("xhci: attach failed at %s (%d)\n", stage, e);
		xhci_quarantine(c, "PCI release", cleanup_error);

		/* Succeeded. */
		return 0;
	}

	kern_logf("xhci: attach failed at %s (%d)\n", stage, e);
	kern_free(c);

	/* Returns the computed result. */
	return e;
}

/* Takes a controller out of service and gives it back. */
static int
xhci_detach(
	struct drv_pci_device *d,
	unsigned flags)
{
	struct xhci_controller *c = drv_pci_device_driver_data(d);
	struct xhci_controller **link;
	int error, had_worker;

	(void)flags;

	/* Classifies the current input character. */
	if (!c)
		return 0;

	/* Handles the had worker condition. */
	had_worker = c->port_worker != NULL;
	if (had_worker)
		xhci_worker_stop(c);

	/* Classifies the current input character. */
	if (c->hcd_registered) {
		/* Checks the operation status. */
		error = drv_usb_hcd_unregister(&c->hcd);
		if (error) {
			/* Checks the operation status. */
			if (had_worker && error == EBUSY)
				(void)xhci_worker_start(c);
			else
				xhci_mark_quarantined(c);

			/* Failed. */
			return error;
		}

		c->hcd_registered = 0;

		/* Classifies the current input character. */
		if (c->quarantined)
			return EBUSY;
	}

	/* Classifies the current input character. */
	if (!c->dma_quiesced) {
		/* Checks the operation status. */
		error = xhci_stop_checked(&c->hcd);
		if (error != 0) {
			xhci_mark_quarantined(c);

			/* Failed. */
			return error;
		}
	}

	/* Handles the irq cookie availability. */
	if (c->irq_cookie != NULL) {
		/* Checks the operation status. */
		error = xhci_irq_disestablish(c);
		if (error != 0) {
			xhci_mark_quarantined(c);

			/* Failed. */
			return error;
		}
	}

	/* Classifies the current input character. */
	if (c->irq_allocated) {
		drv_pci_device_free_irqs(d, &c->irq, 1);
		c->irq_allocated = 0;
	}

	/* Checks the operation status. */
	error = xhci_pci_release(c);
	if (error != 0) {
		xhci_mark_quarantined(c);

		/* Failed. */
		return error;
	}

	drv_pci_device_set_driver_data(d, NULL);
	/* Process each linked entry. */
	for (link = &controllers; *link != NULL; link = &(*link)->next) {
		/* Handles the link condition. */
		if (*link == c) {
			*link = c->next;
			break;
		}
	}

	kern_free(c);

	/* Succeeded. */
	return 0;
}

/*
 * Suspends the controller for S0 idle, following the Save
 * State of xHCI 1.2 section 4.23.2.
 *
 * The gates close (operations wait, submissions do not ring), the
 * transfers that send or control finish (the ones waiting for data, an
 * interrupt poll or a bulk receive, stay), the port worker stops,
 * every running endpoint is stopped with its request left on the ring,
 * the connected root ports go to U3, the controller halts, the
 * registers the Restore State needs are kept and its internal state is
 * saved.  A failure starts everything again and is reported.
 */
static int
xhci_suspend(
	struct drv_pci_device *device)
{
	struct xhci_controller *c;
	unsigned long irq;
	bool streaming;
	int error;

	/* Finds the controller. */
	c = drv_pci_device_driver_data(device);
	if (c == NULL)
		return ENODEV;

	/* An isochronous stream refuses the sleep before the gates close. */
	irq = spin_lock_irqsave(&c->active_lock);
	streaming = xhci_transfer_busy_isoch_locked(c);
	spin_unlock_irqrestore(&c->active_lock, irq);
	if (streaming) {
		kern_logf("xhci: the sleep is refused: an isochronous stream is running\n");
		return EBUSY;
	}

	/* Closes the gates. */
	error = xhci_suspend_gate(c);
	if (error != 0)
		return error;

	/* Waits for the transfers that send or control; on a failure, what was queued meanwhile is rung. */
	error = xhci_suspend_wait_idle(c);
	if (error != 0) {
		xhci_suspend_end(c, true);
		return error;
	}

	/* Stops the port worker, which would read the ports while they sleep. */
	c->suspend_worker = 0;
	if (c->port_worker != NULL) {
		c->suspend_worker = 1;
		xhci_worker_stop(c);
	}

	/* Stops the endpoints; on a failure the stopped ones are rung again. */
	error = xhci_suspend_stop_endpoints(c);
	if (error != 0) {
		xhci_suspend_end(c, true);
		kern_logf("xhci: suspend failed stopping endpoints (%d)\n", error);
		return error;
	}

	/* Suspends the connected root ports. */
	xhci_suspend_ports(c);

	/* Halts the controller and saves its state; on a failure it runs again. */
	error = xhci_suspend_halt(c);
	if (error != 0) {
		(void)xhci_resume_run(c);
		xhci_resume_ports(c);
		xhci_suspend_end(c, true);
		kern_logf("xhci: suspend failed halting (%d)\n", error);
		return error;
	}

	/* Succeeded: the controller sleeps until xhci_resume(). */
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: suspended\n");
	return 0;
}

/*
 * Resumes the controller after S0 idle: the registers are written back
 * and the Restore State brings the internal state back, the controller
 * runs and answers a command, the ports return to U0 and every endpoint is
 * rung.  A controller whose state did not come back is reset in place and
 * its devices are enumerated again (its devices' transfers end with
 * DISCONNECTED, and the USB core takes them away and attaches them anew);
 * one that cannot even be reset is quarantined and the failure reported.
 */
static int
xhci_resume(
	struct drv_pci_device *device)
{
	struct xhci_controller *c;
	int error;

	/* Finds the controller. */
	c = drv_pci_device_driver_data(device);
	if (c == NULL)
		return ENODEV;

	if (c->is_dwc3)
		(void)xhci_dwc3_init_host(c);

	/*
	 * Brings the saved state back.  A controller whose state did not come
	 * back (a Save/Restore Error, which QEMU's xHCI always reports since
	 * it implements no Restore State), or that does not run or answer a
	 * command, is reset and its devices enumerated again.
	 */
	error = xhci_resume_restore(c);
	if (error == 0)
		error = xhci_resume_run(c);
	if (error == 0)
		error = command(c, 0, 0, XHCI_TRB_TYPE(23), NULL);
	if (error != 0) {
		/* Resets the controller and enumerates its ports again. */
		kern_logf("xhci: the saved state did not come back (%d); resetting the controller and enumerating its devices again\n", error);
		error = xhci_resume_reinit(c);
		if (error != 0) {
			xhci_resume_fail(c, "reset", error);
			return error;
		}

		/* Opens the gates; the port worker takes the old devices away and enumerates the ports. */
		xhci_suspend_end(c, false);
		kern_logf_debug(KERN_LOG_CLASS_USB, "xhci: resumed after a reset\n");
		return 0;
	}

	/* Wakes the ports. */
	xhci_resume_ports(c);

	/* Rings the endpoints, opens the gates and starts the port worker again. */
	xhci_suspend_end(c, true);

	/* Succeeded: the controller and its devices run again. */
	kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: resumed\n");
	return 0;
}

/*
 * Resets a controller whose state did not come back from the sleep, and
 * sets the USB core up to enumerate its devices again: every transfer of
 * the devices it knew ends with DISCONNECTED, their slots are gone, the
 * controller is reset and started on its own memory again, and every root
 * port reports a connection change.
 */
static int
xhci_resume_reinit(
	struct xhci_controller *c)
{
	unsigned long irq;
	unsigned port;
	int error;

	/* HALTED makes the interrupt leave the controller alone while it is reset. */
	irq = spin_lock_irqsave(&c->active_lock);

	c->suspend_state = XHCI_SUSPEND_HALTED;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Turns the interrupter off. */
	event_lock(c);
	c->interrupter_enabled = 0U;
	xhci_interrupter_write_locked(c, 1U);
	event_unlock(c);

	/* Stops and resets the controller. */
	error = xhci_reinit_reset(c);
	if (error != 0)
		return error;

	/* Waits for an interrupt handler still running. */
	error = xhci_irq_quiesce(c);
	if (error != 0)
		return error;

	/* Takes the devices' slots and transfers away; the reset controller no longer reaches their memory. */
	error = xhci_reinit_forget_devices(c);
	if (error != 0)
		return error;

	/* Starts the controller on its own memory again. */
	error = xhci_reinit_start(c);
	if (error != 0)
		return error;

	/* The ports were not suspended by this controller's state any more. */
	kern_memset(c->suspended_ports, 0, sizeof(c->suspended_ports));

	/* Every root port reports a connection change, and the gates admit work again. */
	irq = spin_lock_irqsave(&c->active_lock);

	for (port = 0; port < c->ports && port < 256U; port++)
		c->forced_port_change[port / 8U] |= (uint8_t)(1U << (port % 8U));
	c->suspend_state = XHCI_SUSPEND_GATED;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Succeeded: the port worker enumerates the devices again. */
	return 0;
}

/*
 * Forgets the devices' hardware state after the controller lost it: their
 * transfers end with DISCONNECTED, their endpoints are disabled and their
 * slots counted as disabled, so that the USB core's teardown releases them
 * without a command to the controller.  It reports EBUSY when a
 * submission does not leave, which the drain must not cross.
 */
static int
xhci_reinit_forget_devices(
	struct xhci_controller *c)
{
	struct xhci_device *device;
	unsigned long irq;
	uint64_t started;
	uint64_t bound;
	uint64_t now;
	unsigned busy;
	unsigned dci;

	/* The isochronous worker stops before the devices are forgotten. */
	xhci_isoch_worker_stop(c);

	/* dma_quiesced refuses new submissions and tells the drain the hardware no longer reaches the transfers. */
	irq = spin_lock_irqsave(&c->active_lock);

	c->dma_quiesced = 1U;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Waits for submissions and endpoint recoveries under way, which the drain must not cross. */
	started = clock_ticks();
	bound = kern_ms_to_ticks(XHCI_WAIT_MS);
	for (;;) {
		/* Reads the counts. */
		irq = spin_lock_irqsave(&c->active_lock);
		busy = c->submissions_busy + c->endpoint_recoveries_busy;
		spin_unlock_irqrestore(&c->active_lock, irq);
		if (busy == 0U)
			break;

		/* Gives up after the bound: the drain must not cross a submission. */
		now = clock_ticks();
		if (now - started >= bound) {
			kern_logf("xhci: submissions did not leave before the reset (%u)\n", busy);
			return EBUSY;
		}

		/* Lets them run. */
		kern_thread_yield();
	}

	/* Ends every transfer. */
	xhci_controller_drain_requests(c);

	/* Disables every endpoint and slot in the driver's records. */
	irq = spin_lock_irqsave(&c->active_lock);

	for (device = c->devices;
	     device != NULL;
	     device = device->next) {
		/* Each endpoint is off; the slot is gone. */
		for (dci = 1; dci < 32U; dci++)
			device->endpoints[dci].enabled = 0U;
		device->slot_disabled = 1U;
	}

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Gives back the default slot an enumeration held. */
	for (device = c->devices;
	     device != NULL;
	     device = device->next)
		xhci_default_owner_release(c, device);

	/* Succeeded: the devices hold no hardware state. */
	return 0;
}

/* Stops the controller and resets it (HCRST), waiting until it is ready again. */
static int
xhci_reinit_reset(
	struct xhci_controller *c)
{
	uint32_t command_value;
	int error;

	/* Waits for a controller that is ready, and stops it. */
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_CNR, 0);
	if (error != 0)
		return error;

	/* Clears Run/Stop and waits for HCHalted. */
	command_value = rd32(c->operational, XHCI_USBCMD);
	wr32(c->operational, XHCI_USBCMD, command_value & ~(XHCI_CMD_RUN | XHCI_CMD_INTE));
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_HALTED, XHCI_STS_HALTED);
	if (error != 0)
		return error;

	/* Resets it and waits until it is ready again. */
	wr32(c->operational, XHCI_USBCMD, XHCI_CMD_RESET);
	error = wait_bits(c->operational, XHCI_USBCMD, XHCI_CMD_RESET, 0);
	if (error != 0)
		return error;

	/* Waits until the reset controller is ready. */
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_CNR, 0);
	if (error != 0)
		return error;

	/* Succeeded: the controller is reset and halted. */
	return 0;
}

/*
 * Starts a reset controller on the memory it already has: the device
 * context array empty but for the scratchpads, the command and event rings
 * empty, and the interrupter enabled.
 */
static int
xhci_reinit_start(
	struct xhci_controller *c)
{
	struct xhci_erst *erst;
	int error;

	/* Empties the device context array, keeping the scratchpads. */
	kern_memset(c->dcbaa.address, 0, 4096U);
	if (c->scratchpad_count != 0U)
		((uint64_t *)c->dcbaa.address)[0] = c->scratchpad_array.device_address;

	/* Empties the command ring. */
	drv_xhci_command_ring_clear(c->command.dma.address, XHCI_RING_BYTES, &c->command.enqueue, &c->command.cycle);
	c->command_failed = 0;
	c->command_event_ready = 0;
	c->default_slot = 0;

	/* Empties the event ring; its segment table stays as it was. */
	kern_memset(c->event_memory.address, 0, 4096U);
	c->event_dequeue = 0;
	c->event_cycle = 1;
	erst = c->erst_memory.address;
	erst->address = c->event_memory.device_address;
	erst->size = XHCI_RING_TRBS;
	kern_io_write_barrier();

	/* Points the controller at its memory and enables the interrupter, as the start does. */
	wr64(c->operational, XHCI_DCBAAP, c->dcbaa.device_address);
	wr64(c->operational, XHCI_CRCR, c->command.dma.device_address | 1U);
	wr32(c->runtime, XHCI_ERSTSZ, 1);
	wr64(c->runtime, XHCI_ERSTBA, c->erst_memory.device_address);
	wr64(c->runtime, XHCI_ERDP, c->event_memory.device_address);
	wr32(c->runtime, XHCI_IMOD, KERN_XHCI_IMOD);
	event_lock(c);
	c->interrupter_enabled = 1U;
	xhci_interrupter_write_locked(c, 1U);
	event_unlock(c);
	wr32(c->operational, XHCI_CONFIG, c->max_slots);

	/* The hardware may reach the rings again. */
	c->dma_quiesced = 0U;

	/* Runs it. */
	wr32(c->operational, XHCI_USBSTS, 0xffffffffU);
	wr32(c->operational, XHCI_USBCMD, XHCI_CMD_RUN | XHCI_CMD_INTE);
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_HALTED, 0);
	if (error != 0)
		return error;

	/* Succeeded: the controller runs with no device. */
	return 0;
}

/* Tells whether a reset after the sleep reports a root port's connection as changed. */
static int
xhci_port_forced(
	const struct xhci_controller *c,
	unsigned port)
{
	/* A port beyond the bitmap has no forced change. */
	if (port >= 256U)
		return 0;

	/* The port's bit. */
	if ((c->forced_port_change[port / 8U] & (1U << (port % 8U))) != 0)
		return 1;

	/* No forced change. */
	return 0;
}

/*
 * Gives a controller that did not come back from the sleep up: it is
 * quarantined (its devices fail their requests and are gone for the
 * system) and the gates open, so that nothing waits for it forever.
 */
static void
xhci_resume_fail(
	struct xhci_controller *c,
	const char *stage,
	int error)
{
	/* Quarantines the controller and lets the waiting operations see it. */
	xhci_mark_quarantined(c);
	c->suspend_worker = 0;
	xhci_suspend_end(c, false);

	/* Says why. */
	kern_logf("xhci: the controller did not come back from the sleep at %s (%d); USB is unavailable until a restart\n", stage, error);
}

/* Closes the gates of a running controller; one in another transition refuses with EBUSY. */
static int
xhci_suspend_gate(
	struct xhci_controller *c)
{
	unsigned long irq;
	const char *reason;
	unsigned state;

	/* Moves to GATED under the lock the gates read it under. */
	irq = spin_lock_irqsave(&c->active_lock);

	if (c->quarantined ||
	    c->dma_quiesced ||
	    c->controller_stopping ||
	    c->suspend_state != XHCI_SUSPEND_NONE) {
		/* Takes the reason under the lock; the log is written outside it. */
		state = c->suspend_state;
		if (c->quarantined)
			reason = "the controller is quarantined";
		else if (c->dma_quiesced)
			reason = "the controller's DMA is stopped";
		else if (c->controller_stopping)
			reason = "the controller is being stopped";
		else
			reason = NULL;
		spin_unlock_irqrestore(&c->active_lock, irq);

		if (reason != NULL)
			kern_logf("xhci: the sleep is refused: %s\n", reason);
		else
			kern_logf("xhci: the sleep is refused: another suspend or resume is under way (state %u)\n", state);
		return EBUSY;
	}

	/*
	 * GATED makes operations wait and submissions leave the doorbell
	 * alone, except that, from here until the wait for idle decided, the
	 * submissions of the transfers the wait is for ring it, so that they
	 * can finish.
	 */
	c->suspend_state = XHCI_SUSPEND_GATED;
	c->suspend_retry_open = 1U;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Succeeded: no new operation starts. */
	return 0;
}

/*
 * Waits until no operation, command, recovery or transfer that sends or
 * controls is running; refuses with EBUSY after
 * XHCI_SUSPEND_IDLE_MS.
 */
static int
xhci_suspend_wait_idle(
	struct xhci_controller *c)
{
	struct drv_xhci_idle_counts counts;
	enum drv_xhci_idle_busy busy;
	uint64_t deadline;
	uint64_t now;
	unsigned long irq;
	unsigned slot;
	unsigned dci;

	/* Looks again and again until nothing runs or the time is up. */
	deadline = clock_ticks() + kern_ms_to_ticks(XHCI_SUSPEND_IDLE_MS);
	for (;;) {
		/*
		 * Looks at the counts and the active transfers.  The retries of
		 * a Transaction Error are let in while this waits, so a TD that
		 * was halted can run again and finish, and so are the doorbells of
		 * the transfers submitted meanwhile that this waits for; the same
		 * hold that finds nothing running shuts them out again, so no
		 * retry starts and no transfer is rung after the suspend went on.
		 */
		irq = spin_lock_irqsave(&c->active_lock);

		c->suspend_retry_open = 1U;
		slot = 0U;
		dci = 0U;
		kern_memset(&counts, 0, sizeof(counts));
		counts.transfer = xhci_transfer_busy_locked(c, &slot, &dci) ? 1U : 0U;
		counts.operations = c->operations_busy;
		counts.recoveries = c->endpoint_recoveries_busy;
		counts.completions = c->completion_dispatch_busy;
		if (c->isoch_dispatch_busy != 0 || c->isoch_working != 0)
			counts.isoch = 1U;

		/* A command may still poll. */
		counts.commands = __atomic_load_n(&c->command_busy, __ATOMIC_ACQUIRE);
		busy = drv_xhci_idle_busy(&counts);

		/* Closes the retries when this wait ends, in the hold that decided it. */
		now = clock_ticks();
		if (busy == DRV_XHCI_IDLE_BUSY_NONE || now >= deadline)
			c->suspend_retry_open = 0U;

		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Nothing runs any more. */
		if (busy == DRV_XHCI_IDLE_BUSY_NONE)
			return 0;

		/* Gives the suspend up when the time is up, and says what ran. */
		if (now >= deadline) {
			kern_logf("xhci: the sleep is refused: %s still runs after %u ms (slot %u endpoint %u; operations %u, commands %u, recoveries %u, completions %u, isochronous %u)\n",
				  drv_xhci_idle_busy_name(busy),
				  (unsigned)XHCI_SUSPEND_IDLE_MS, slot, dci,
				  counts.operations, counts.commands,
				  counts.recoveries, counts.completions,
				  counts.isoch);
			return EBUSY;
		}

		/* Makes the worker look at the retries that were held back. */
		if (c->isoch_worker != NULL)
			xhci_isoch_wake(c, 0);

		/* Waits a little. */
		xhci_sleep_ms(XHCI_LINK_WAIT_MS);
	}
}

/* Tells whether any endpoint runs a transfer that sends or controls, under active_lock. */
static bool
xhci_transfer_busy_locked(
	struct xhci_controller *c,
	unsigned *slot,
	unsigned *dci_busy)
{
	struct xhci_device *device;
	struct xhci_request *request;
	struct drv_usb_endpoint *endpoint;
	enum drv_usb_transfer_type type;
	unsigned dci;
	int busy;

	/* Looks at every endpoint of every device. */
	for (device = c->devices;
	     device != NULL;
	     device = device->next) {
		/* Looks at each endpoint's active request. */
		for (dci = 1; dci < 32U; dci++) {
			/* An endpoint without a request runs nothing. */
			request = device->endpoints[dci].active;
			if (request == NULL || request->urb == NULL)
				continue;

			/*
			 * A transfer that waits for data from the device (an
			 * interrupt poll, a network adapter's bulk receive) may
			 * stay across the sleep: stopped, it runs on when the
			 * endpoint is rung again.  Anything that sends or controls
			 * is waited for.
			 */
			endpoint = drv_usb_urb_endpoint(request->urb);
			type = drv_usb_endpoint_type(endpoint);
			if (!drv_xhci_suspend_waits_for(
				    type == DRV_USB_TRANSFER_INTERRUPT ? 1U : 0U,
				    type == DRV_USB_TRANSFER_BULK ? 1U : 0U,
				    request->input ? 1U : 0U))
				continue;

			/* A transfer that sends or controls runs. */
			*slot = device->slot;
			*dci_busy = dci;
			return true;
		}
	}

	/* An isochronous stream, or its owner at work. */
	for (device = c->devices;
	     device != NULL;
	     device = device->next) {
		for (dci = 1; dci < 32U; dci++) {
			busy = xhci_isoch_busy_locked(&device->endpoints[dci]);
			if (busy) {
				*slot = device->slot;
				*dci_busy = dci;
				return true;
			}
		}
	}

	/* Only transfers waiting for data run. */
	return false;
}

/* Stops every running endpoint of every device with Stop Endpoint (Suspend set). */
static int
xhci_suspend_stop_endpoints(
	struct xhci_controller *c)
{
	struct xhci_device *device;
	unsigned completion;
	unsigned state;
	unsigned dci;
	int error;

	/* Stops each endpoint that runs. */
	for (device = c->devices;
	     device != NULL;
	     device = device->next) {
		/* Skips a device being taken away. */
		if (device->slot == 0 || device->slot_disabled || device->quiescing)
			continue;

		/* Stops its running endpoints. */
		for (dci = 1; dci < 32U; dci++) {
			/* Only an enabled endpoint the controller runs needs stopping. */
			state = xhci_endpoint_state(c, device, dci);
			if (!device->endpoints[dci].enabled || state != DRV_XHCI_ENDPOINT_RUNNING)
				continue;

			/* Stop Endpoint (type 15) with Suspend (bit 23); the controller answers Context State Error when it stopped meanwhile. */
			completion = 0;
			error = command_ex(c, 0, 0, XHCI_TRB_TYPE(15) | (dci << 16) | (1U << 23) | XHCI_TRB_SLOT(device->slot), NULL, &completion);
			if (error != 0 && completion != 19U)
				return error;
		}
	}

	/* Succeeded: no endpoint runs. */
	return 0;
}

/* Puts every root port with an enabled device in U0 into U3, and marks it. */
static void
xhci_suspend_ports(
	struct xhci_controller *c)
{
	uint32_t status;
	unsigned port;
	unsigned link;
	int error;

	/* Looks at each root port. */
	kern_memset(c->suspended_ports, 0, sizeof(c->suspended_ports));
	kern_memset(c->suspended_super, 0, sizeof(c->suspended_super));
	for (port = 0; port < c->ports && port < 256U; port++) {
		/* Only a connected, enabled port in U0 is suspended. */
		status = rd32(c->operational, XHCI_PORTSC(port));
		link = (status & XHCI_PORT_PLS_MASK) >> XHCI_PORT_PLS_SHIFT;
		if ((status & XHCI_PORT_CCS) == 0 ||
		    (status & XHCI_PORT_PED) == 0 ||
		    link != XHCI_LINK_U0)
			continue;

		/* Keeps the speed class, which the resume needs and the link will not show while it sleeps. */
		if (drv_xhci_port_speed_id(status) >= DRV_XHCI_PORTSC_SPEED_SUPER)
			c->suspended_super[port / 8U] |= (uint8_t)(1U << (port % 8U));

		/* Writes U3 and waits for it. */
		xhci_port_link_set(c, port, XHCI_LINK_U3);
		error = xhci_port_link_wait(c, port, XHCI_LINK_U3, DRV_XHCI_U3_ENTRY_MS);
		if (error != 0)
			kern_logf("xhci: port %u did not suspend (%d)\n", port + 1U, error);

		/* Marks the port, which the resume wakes; a port that is still in U0 is found so and left alone. */
		c->suspended_ports[port / 8U] |= (uint8_t)(1U << (port % 8U));
	}
}

/*
 * Halts the controller, turns its interrupter off, waits for the
 * interrupt handler, keeps the registers the Restore State needs, and
 * saves the internal state (CSS).
 */
static int
xhci_suspend_halt(
	struct xhci_controller *c)
{
	uint32_t command;
	uint32_t status;
	unsigned long irq;
	int error;

	/* Clears Run/Stop and waits for HCHalted. */
	command = rd32(c->operational, XHCI_USBCMD);
	wr32(c->operational, XHCI_USBCMD, command & ~(XHCI_CMD_RUN | XHCI_CMD_INTE));
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_HALTED, XHCI_STS_HALTED);
	if (error != 0)
		return error;

	/* Turns the interrupter off and discards a pending interrupt. */
	event_lock(c);
	c->interrupter_enabled = 0U;
	xhci_interrupter_write_locked(c, 1U);
	event_unlock(c);

	/* Waits for an interrupt handler still running. */
	error = xhci_irq_quiesce(c);
	if (error != 0)
		return error;

	/* Keeps the registers the Restore State needs. */
	c->saved_dnctrl = rd32(c->operational, XHCI_DNCTRL);
	c->saved_config = rd32(c->operational, XHCI_CONFIG);
	c->saved_dcbaap = (uint64_t)rd32(c->operational, XHCI_DCBAAP) | (uint64_t)rd32(c->operational, XHCI_DCBAAP + 4U) << 32;
	c->saved_imod = rd32(c->runtime, XHCI_IMOD);
	c->saved_erstsz = rd32(c->runtime, XHCI_ERSTSZ);
	c->saved_erstba = (uint64_t)rd32(c->runtime, XHCI_ERSTBA) | (uint64_t)rd32(c->runtime, XHCI_ERSTBA + 4U) << 32;

	/* Saves the internal state and waits for the save to end. */
	wr32(c->operational, XHCI_USBCMD, (command & ~(XHCI_CMD_RUN | XHCI_CMD_INTE)) | XHCI_CMD_CSS);
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_SSS, 0);
	if (error != 0)
		return error;

	/* Refuses a save the controller reports as failed. */
	status = rd32(c->operational, XHCI_USBSTS);
	if ((status & XHCI_STS_SRE) != 0)
		return EIO;

	/*
	 * Empties the command ring, which the halted controller no longer
	 * reads; the restore starts it at the top.  A command still in
	 * flight owns the ring, and nothing is written under it: the
	 * controller is reset when it resumes instead.
	 *
	 * Procedure referenced: Linux 7.2 drivers/usb/host/xhci.c
	 * (xhci_clear_command_ring): the command ring is emptied after a halt,
	 * and the enqueue place and the cycle state of the driver start over.
	 */
	if (__atomic_exchange_n(&c->command_busy, 1U, __ATOMIC_ACQ_REL) != 0U) {
		kern_logf("xhci: a command is still on the command ring; the controller is reset when it resumes\n");
		c->suspend_reinit = 1U;
	} else {
		/* The ring is held while it is written, so that no command starts under the clear. */
		drv_xhci_command_ring_clear(c->command.dma.address, XHCI_RING_BYTES, &c->command.enqueue, &c->command.cycle);
		__atomic_store_n(&c->command_busy, 0U, __ATOMIC_RELEASE);
	}

	/* HALTED makes the interrupt leave the controller alone from now on. */
	irq = spin_lock_irqsave(&c->active_lock);

	c->suspend_state = XHCI_SUSPEND_HALTED;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Succeeded: the controller's state is saved. */
	return 0;
}

/*
 * Writes the kept registers back and restores the internal state (CRS).
 * It reports ESTALE for a Save/Restore Error (the internal state did not
 * come back) and EIO for a Host Controller Error or a controller that is
 * not ready.
 */
static int
xhci_resume_restore(
	struct xhci_controller *c)
{
	uint64_t dequeue;
	uint32_t status;
	int error;

	/* A command ring that is not at the top of a 64 byte block cannot be written to CRCR: the state is not the one the sleep began with. */
	if (c->suspend_reinit != 0U) {
		c->suspend_reinit = 0U;
		return ESTALE;
	}
	if ((c->command.enqueue & 3U) != 0U) {
		kern_logf("xhci: the command ring is not at the top of a 64 byte block (%u); the controller is reset\n", c->command.enqueue);
		return ESTALE;
	}

	/* Refuses a controller that did not leave D3hot ready. */
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_CNR, 0);
	if (error != 0)
		return error;

	/* Writes the operational registers back. */
	wr32(c->operational, XHCI_DNCTRL, c->saved_dnctrl);
	wr64(c->operational, XHCI_DCBAAP, c->saved_dcbaap);
	wr32(c->operational, XHCI_CONFIG, c->saved_config);

	/* Writes the interrupter back, its dequeue pointer at the driver's place in the event ring. */
	dequeue = c->event_memory.device_address + (uint64_t)c->event_dequeue * sizeof(struct xhci_trb);
	wr32(c->runtime, XHCI_ERSTSZ, c->saved_erstsz);
	wr64(c->runtime, XHCI_ERSTBA, c->saved_erstba);
	wr64(c->runtime, XHCI_ERDP, dequeue);
	wr32(c->runtime, XHCI_IMOD, c->saved_imod);

	/* Points the command ring at the driver's place in it. */
	wr64(c->operational, XHCI_CRCR, drv_xhci_crcr_value(c->command.dma.device_address, c->command.enqueue, c->command.cycle));

	/* Restores the internal state and waits for the restore to end. */
	wr32(c->operational, XHCI_USBCMD, XHCI_CMD_CRS);
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_RSS, 0);
	if (error != 0)
		return error;

	/* Refuses a controller in error, and reports a restore that failed. */
	status = rd32(c->operational, XHCI_USBSTS);
	if ((status & XHCI_STS_HCE) != 0)
		return EIO;
	if ((status & XHCI_STS_SRE) != 0)
		return ESTALE;

	/* Succeeded: the controller has its state again. */
	return 0;
}

/* Sets Run/Stop with interrupts and turns the interrupter on again. */
static int
xhci_resume_run(
	struct xhci_controller *c)
{
	unsigned long irq;
	int error;

	/* The interrupt may touch the controller again. */
	irq = spin_lock_irqsave(&c->active_lock);

	c->suspend_state = XHCI_SUSPEND_GATED;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Turns the interrupter on. */
	event_lock(c);
	c->interrupter_enabled = 1U;
	xhci_interrupter_write_locked(c, 1U);
	event_unlock(c);

	/* Runs the controller and waits for it to leave HCHalted. */
	wr32(c->operational, XHCI_USBCMD, XHCI_CMD_RUN | XHCI_CMD_INTE);
	error = wait_bits(c->operational, XHCI_USBSTS, XHCI_STS_HALTED, 0);
	if (error != 0)
		return error;

	/* Succeeded: the controller runs. */
	return 0;
}

/*
 * Wakes the root ports the suspend put in U3.
 *
 * Each port is brought back by its own state: a USB 3 port is told U0 and
 * has 500 milliseconds for its link to train again; a USB 2 port signals
 * Resume for 20 milliseconds, is told U0, and its device has 10
 * milliseconds to recover.  Every port is written first and then they are
 * waited for together, so that the ports do not add up.  A port whose link
 * did not come back, or whose device went away or was replaced, is lost:
 * it is reported as a changed connection, so that the USB core takes its
 * device away and enumerates the port again, and its device is not rung.
 */
static void
xhci_resume_ports(
	struct xhci_controller *c)
{
	uint8_t lost[32];
	enum drv_xhci_port_resume_step step;
	unsigned long irq;
	uint64_t now_ms;
	uint32_t status;
	unsigned guard;
	unsigned pending;
	unsigned port;
	unsigned recovery;
	unsigned super;

	/* Nothing is lost yet, and no USB 2 port has come back. */
	kern_memset(lost, 0, sizeof(lost));
	recovery = 0;
	pending = 0;

	/* Starts each marked port and writes what its state asks. */
	now_ms = kern_ticks_to_ms(clock_ticks());
	for (port = 0; port < c->ports && port < 256U; port++) {
		/* Skips a port the suspend did not put in U3. */
		if ((c->suspended_ports[port / 8U] & (1U << (port % 8U))) == 0)
			continue;

		/* Starts the port from the state it is in. */
		status = rd32(c->operational, XHCI_PORTSC(port));
		super = (c->suspended_super[port / 8U] >> (port % 8U)) & 1U;
		step = drv_xhci_port_resume_begin(&c->port_resume[port], super, status, now_ms);
		xhci_resume_port_apply(c, port, step, lost, &recovery);
		if (step == DRV_XHCI_RESUME_STEP_LOST || step == DRV_XHCI_RESUME_STEP_DONE)
			xhci_resume_port_log(c, port, 0U, status, step == DRV_XHCI_RESUME_STEP_LOST);
		if (c->port_resume[port].phase != DRV_XHCI_RESUME_PHASE_END)
			pending++;
	}

	/* Waits for the ports together, a millisecond at a time; the guard ends the wait when the clock stands still. */
	guard = 0;
	while (pending != 0 && guard < 4U * DRV_XHCI_U3_EXIT_MS) {
		xhci_sleep_ms(1U);
		guard++;
		now_ms = kern_ticks_to_ms(clock_ticks());

		/* Looks at each port that is still on its way. */
		pending = 0;
		for (port = 0; port < c->ports && port < 256U; port++) {
			/* Skips a port that is decided. */
			if (c->port_resume[port].phase != DRV_XHCI_RESUME_PHASE_SIGNAL &&
			    c->port_resume[port].phase != DRV_XHCI_RESUME_PHASE_EXIT)
				continue;

			/* Follows the port. */
			status = rd32(c->operational, XHCI_PORTSC(port));
			step = drv_xhci_port_resume_poll(&c->port_resume[port], status, now_ms);
			xhci_resume_port_apply(c, port, step, lost, &recovery);
			if (step == DRV_XHCI_RESUME_STEP_LOST || step == DRV_XHCI_RESUME_STEP_DONE)
				xhci_resume_port_log(c, port, now_ms - c->port_resume[port].started_ms, status, step == DRV_XHCI_RESUME_STEP_LOST);
			if (c->port_resume[port].phase != DRV_XHCI_RESUME_PHASE_END)
				pending++;
		}
	}

	/* A port still waiting when the guard ended the wait is lost. */
	for (port = 0; port < c->ports && port < 256U && pending != 0; port++) {
		/* Skips a port that is decided. */
		if (c->port_resume[port].phase != DRV_XHCI_RESUME_PHASE_SIGNAL &&
		    c->port_resume[port].phase != DRV_XHCI_RESUME_PHASE_EXIT)
			continue;

		/* Gives it up. */
		status = rd32(c->operational, XHCI_PORTSC(port));
		c->port_resume[port].phase = DRV_XHCI_RESUME_PHASE_END;
		xhci_resume_port_apply(c, port, DRV_XHCI_RESUME_STEP_LOST, lost, &recovery);
		xhci_resume_port_log(c, port, now_ms - c->port_resume[port].started_ms, status, 1);
	}

	/* A USB 2 device needs its recovery time before the first transaction. */
	if (recovery != 0)
		xhci_sleep_ms(DRV_XHCI_RESUME_RECOVERY_MS + DRV_XHCI_TICK_MS);

	/* Reports the lost ports as changed connections, and no port is marked any more. */
	irq = spin_lock_irqsave(&c->active_lock);

	for (port = 0; port < 32U; port++) {
		c->resume_lost_ports[port] |= lost[port];
		c->forced_port_change[port] |= lost[port];
	}
	kern_memset(c->suspended_ports, 0, sizeof(c->suspended_ports));
	kern_memset(c->suspended_super, 0, sizeof(c->suspended_super));

	spin_unlock_irqrestore(&c->active_lock, irq);
}

/*
 * Carries out the step a port's return decided: writes the link state it
 * asks for, notes a USB 2 port that came back (which needs its recovery
 * time), and marks a lost port.
 */
static void
xhci_resume_port_apply(
	struct xhci_controller *c,
	unsigned port,
	enum drv_xhci_port_resume_step step,
	uint8_t *lost,
	unsigned *recovery)
{
	/* Writes the Resume signal or U0. */
	if (step == DRV_XHCI_RESUME_STEP_WRITE_RESUME)
		xhci_port_link_set(c, port, XHCI_LINK_RESUME);
	else if (step == DRV_XHCI_RESUME_STEP_WRITE_U0)
		xhci_port_link_set(c, port, XHCI_LINK_U0);

	/* A port that came back; a USB 2 one needs its recovery time. */
	if (step == DRV_XHCI_RESUME_STEP_DONE && c->port_resume[port].super == 0U)
		*recovery = 1U;

	/* A lost port is marked, which reports it as changed. */
	if (step == DRV_XHCI_RESUME_STEP_LOST)
		lost[port / 8U] |= (uint8_t)(1U << (port % 8U));
}

/*
 * Reports a port's return: one that took longer than the old fixed wait
 * says how long, and one that did not come back says its state, so that
 * the log tells a late link from a lost one.
 */
static void
xhci_resume_port_log(
	struct xhci_controller *c,
	unsigned port,
	uint64_t elapsed_ms,
	uint32_t portsc,
	int lost)
{
	struct drv_pci_address address;

	/* Names the controller the way its attach does. */
	drv_pci_device_address(c->pci, &address);

	/* A lost port. */
	if (lost) {
		kern_logf("xhci: pci %04x:%02x:%02x.%u port %u did not resume (portsc %08x after %u ms); enumerated again\n",
			   address.segment, address.bus, address.device,
			   address.function, port + 1U, portsc,
			   (unsigned)elapsed_ms);
		return;
	}

	/* A port that came back late is worth a line; one that came back at once is not. */
	if (drv_xhci_port_resume_slow(c->port_resume[port].super, elapsed_ms))
		kern_logf_debug(KERN_LOG_CLASS_USB,
			"xhci: pci %04x:%02x:%02x.%u port %u resumed after %u ms\n",
			address.segment, address.bus, address.device,
			address.function, port + 1U, (unsigned)elapsed_ms);
}

/*
 * Rings every enabled endpoint of every device, which runs the requests the
 * suspend left on the rings and those queued while the gates were closed.
 * The caller holds active_lock, the lock the submissions ring under.
 */
static void
xhci_resume_endpoints_locked(
	struct xhci_controller *c)
{
	struct xhci_device *device;
	struct xhci_endpoint *endpoint;
	unsigned dci;
	unsigned stream;

	/* Each device's endpoints. */
	for (device = c->devices;
	     device != NULL;
	     device = device->next) {
		/* Skips a device being taken away. */
		if (device->slot == 0 || device->slot_disabled || device->quiescing)
			continue;

		/* Skips a device on a port that did not come back: the USB core takes it away, which ends its requests. */
		if (device->root_port != 0U && device->root_port <= 256U &&
		    (c->resume_lost_ports[(device->root_port - 1U) / 8U] &
		     (1U << ((device->root_port - 1U) % 8U))) != 0)
			continue;

		/* Rings each enabled endpoint, each of its streams when it has them. */
		for (dci = 1; dci < 32U; dci++) {
			/* Skips an endpoint that is not enabled. */
			endpoint = &device->endpoints[dci];
			if (!endpoint->enabled)
				continue;

			/* An endpoint without streams is rung once. */
			if (endpoint->maximum_stream_id == 0) {
				xhci_ring_doorbell(c, device->slot, dci);
				continue;
			}

			/* Rings each stream. */
			for (stream = 1; stream <= endpoint->maximum_stream_id; stream++) {
				xhci_ring_doorbell(c,
						   device->slot,
						   dci | (stream << 16));
			}
		}
	}
}

/*
 * Opens the gates and starts the port worker again when the suspend
 * stopped it.  With ring, every endpoint is rung first, in the same hold
 * of active_lock: a submission while the gates were closed queued its TD
 * without the doorbell, and one that came between a separate ring and the
 * opening would wait on its ring until another doorbell.
 */
static void
xhci_suspend_end(
	struct xhci_controller *c,
	bool ring)
{
	unsigned long irq;
	int error;

	/* The doorbells for what waits on the rings, then NONE, which lets the operations in and the submissions ring again. */
	irq = spin_lock_irqsave(&c->active_lock);

	if (ring)
		xhci_resume_endpoints_locked(c);
	kern_memset(c->resume_lost_ports, 0, sizeof(c->resume_lost_ports));
	c->suspend_state = XHCI_SUSPEND_NONE;
	c->suspend_retry_open = 0U;

	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Makes the isochronous worker look at its endpoints: it left work that came while the controller slept. */
	if (c->isoch_worker != NULL)
		xhci_isoch_wake(c, 0);

	/* Starts the port worker again, which also looks at the ports for changes made during the sleep. */
	if (c->suspend_worker) {
		c->suspend_worker = 0;
		error = xhci_worker_start(c);
		if (error != 0)
			kern_logf("xhci: the port worker did not start again (%d)\n", error);

		/* Makes the worker look at the ports at once. */
		port_change_defer(c);
	}
}

/* Writes a port's link state with the strobe. */
static void
xhci_port_link_set(
	struct xhci_controller *c,
	unsigned port,
	unsigned link)
{
	uint32_t status;

	/* Writes the new link state into a neutral value. */
	status = drv_xhci_port_link_value(rd32(c->operational, XHCI_PORTSC(port)), link);
	wr32(c->operational, XHCI_PORTSC(port), status);
}

/* Waits for a port's link to reach a state; ETIMEDOUT after the given milliseconds. */
static int
xhci_port_link_wait(
	struct xhci_controller *c,
	unsigned port,
	unsigned link,
	unsigned milliseconds)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t status;

	/* Looks at the link until it is there or the time is up. */
	deadline = clock_ticks() + kern_ms_to_ticks(milliseconds);
	for (;;) {
		/* The link is there. */
		status = rd32(c->operational, XHCI_PORTSC(port));
		if (((status & XHCI_PORT_PLS_MASK) >> XHCI_PORT_PLS_SHIFT) == link)
			return 0;

		/* Gives up when the time is up. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Lets other threads run meanwhile. */
		kern_thread_yield();
	}
}

/* Sleeps for some milliseconds. */
static void
xhci_sleep_ms(
	unsigned milliseconds)
{
	/* Sleeps until the tick the time ends at. */
	kern_thread_sleep_until(clock_ticks() + kern_ms_to_ticks(milliseconds));
}

/* The same immutable plan drives publication and short-event accounting. */
static int
xhci_sg_plan(
	struct xhci_request *request,
	size_t length)
{
	struct drv_dma_segment segment;
	size_t remaining, chunk;
	unsigned index, count;

	request->normal_count = 0;

	/* Checks the remaining item count. */
	count = drv_dma_vector_count(request->vector);
	if (count == 0 || count > DRV_DMA_VECTOR_MAX_SEGMENTS ||
	    length > DRV_DMA_VECTOR_MAX_SIZE) {
		/* Failed. */
		return EINVAL;
	}

	/* Checks the current data length. */
	if (length == 0) {
		request->normal_count = 1;
		request->normal[0].address = 0;
		request->normal[0].length = 0;

		/* Succeeded. */
		return 0;
	}

	remaining = length;
	/* Process each remaining element. */
	for (index = 0; index < count && remaining != 0; index++) {
		/* Checks the drv dma vector segment result. */
		if (drv_dma_vector_segment(request->vector, index, &segment) !=
			    0 ||
		    segment.length == 0 ||
		    segment.length - 1U > UINT64_MAX - segment.address) {
			/* Failed. */
			return EINVAL;
		}

		/* Handles the segment condition. */
		if (segment.length > remaining)
			segment.length = remaining;
		/* Process each remaining element. */
		while (segment.length != 0) {
			/* Handles the chunk condition. */
			chunk = 0x10000U - (size_t)(segment.address & 0xffffU);
			if (chunk > segment.length)
				chunk = segment.length;

			/* Handles the request condition. */
			if (request->normal_count ==
			    DRV_DMA_VECTOR_MAX_SEGMENTS) {
				/* Returns the computed result. */
				return E2BIG;
			}
			request->normal[request->normal_count].address =
				segment.address;
			request->normal[request->normal_count++].length = chunk;
			segment.address += chunk;
			segment.length -= chunk;
			remaining -= chunk;
		}
	}

	/* Returns the computed result. */
	return remaining == 0 ? 0 : EINVAL;
}

/* Reports how much of a scattered transfer actually moved. */
static int
xhci_sg_short(
	const struct xhci_request *request,
	unsigned offset,
	size_t residual,
	size_t *actual)
{
	size_t prefix;
	unsigned index;

	/* Handles the actual availability. */
	if (actual == NULL || offset >= request->normal_count ||
	    request->normal[offset].length == 0 ||
	    residual > request->normal[offset].length) {
		/* Succeeded. */
		return 0;
	}
	prefix = 0;
	/* Process each remaining element. */
	for (index = 0; index < offset; index++)
		prefix += request->normal[index].length;
	*actual = prefix + request->normal[offset].length - residual;
	/* Reports operation failure. */
	return 1;
}

/* Appends the descriptors a scattered transfer needs to a ring. */
static void
xhci_sg_enqueue(
	struct xhci_ring *ring,
	const struct xhci_request *request,
	int input,
	size_t packet_size,
	int zero_packet)
{
	struct drv_xhci_normal_words words;
	size_t cumulative;
	unsigned index;
	int last_trb;

	/* Pushes one chained TRB for each segment of the payload; the last ends the TD. */
	cumulative = 0;
	for (index = 0; index < request->normal_count; index++) {
		cumulative += request->normal[index].length;
		last_trb = 0;
		if (index + 1U == request->normal_count)
			last_trb = 1;
		drv_xhci_normal_payload_words(
			request->normal[index].length,
			request->length,
			cumulative,
			packet_size,
			input,
			last_trb,
			&words);
		(void)ring_push(ring, request->normal[index].address,
				words.status, words.control);
		io_stats_record(IO_XHCI_DATA_TRB,
				request->normal[index].length);
	}

	/* The terminating zero-length packet is a TD of its own after the payload's. */
	if (zero_packet) {
		drv_xhci_normal_zero_words(&words);
		(void)ring_push(ring, 0, words.status, words.control);
		io_stats_record(IO_XHCI_DATA_TRB, 0);
	}
}

/*
 * XHCI
 */

/*
 * Isochronous endpoints.  Each isochronous endpoint keeps a FIFO
 * of requests whose TDs (one Isoch TRB each) are on its ring; the
 * bookkeeping is pci-xhci-isoch.c's, under active_lock.  Events are matched
 * by the TRB they name; finished requests go to their own completion list,
 * delivered even while a command holds the ring (an isochronous callback
 * only wakes a thread).  A skip wait that no TD event ends, and a halt, are
 * the worker's: it owns the endpoint for its commands, as a cancel does
 * for its own.  An owner whose commands fail leaves the endpoint RETAINED,
 * its TDs and DMA kept until the controller's DMA is quiesced.
 */

/* Makes an isochronous endpoint's bookkeeping and starts the worker; 0 or ENOMEM. */
static int
xhci_isoch_open(
	struct xhci_controller *c,
	struct drv_xhci_isoch **isoch)
{
	struct drv_xhci_isoch *made;
	int error;

	/* The bookkeeping, for a ring of its TRBs less the link. */
	made = kern_malloc(sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	drv_xhci_isoch_init(made, XHCI_RING_TRBS - 1U);

	/* The worker, once for the controller (two endpoints configured at once start one). */
	error = xhci_endpoint_worker_ensure(c);
	if (error != 0) {
		kern_free(made);
		return error;
	}

	/* Succeeded: the caller publishes it once the endpoint is configured. */
	*isoch = made;
	return 0;
}

/*
 * Starts the controller's worker unless it runs.  An isochronous endpoint
 * needs it for its skip waits and halts, a bulk or interrupt endpoint for
 * the retry of a Transaction Error; two endpoints configured at once start
 * one.  0, or the error that left no worker.
 */
static int
xhci_endpoint_worker_ensure(
	struct xhci_controller *c)
{
	unsigned started;
	int error;

	/* The worker, once for the controller. */
	started = __atomic_exchange_n(&c->isoch_worker_made, 1U, __ATOMIC_ACQ_REL);
	if (started == 0U) {
		error = xhci_isoch_worker_start(c);
		if (error != 0) {
			__atomic_store_n(&c->isoch_worker_made, 0U, __ATOMIC_RELEASE);
			return error;
		}
	}

	/* Succeeded: the worker runs. */
	return 0;
}

/* Tells which TRB of an endpoint's ring an address names; 0, or ENOENT (the link TRB names slot 0). */
static int
xhci_isoch_slot(
	const struct xhci_endpoint *ep,
	uint64_t pointer,
	unsigned *slot)
{
	uint64_t base;
	uint64_t offset;
	unsigned index;

	/* Within the ring, on a TRB's boundary. */
	base = ep->ring.dma.device_address;
	if (pointer < base)
		return ENOENT;
	offset = pointer - base;
	if (offset % sizeof(struct xhci_trb) != 0U)
		return ENOENT;
	if (offset / sizeof(struct xhci_trb) >= XHCI_RING_TRBS)
		return ENOENT;
	index = (unsigned)(offset / sizeof(struct xhci_trb));

	/* The link TRB is followed by the first. */
	if (index == XHCI_RING_TRBS - 1U)
		index = 0U;

	/* Succeeded: the slot. */
	*slot = index;
	return 0;
}

/* Gives a packet result of the bookkeeping as the USB core's. */
static enum drv_usb_iso_status
xhci_isoch_status(
	unsigned result)
{
	/* Each result; one without a result was not served. */
	switch (result) {
	case DRV_XHCI_ISO_OK:
		return DRV_USB_ISO_OK;
	case DRV_XHCI_ISO_SHORT:
		return DRV_USB_ISO_SHORT;
	case DRV_XHCI_ISO_ERROR:
		return DRV_USB_ISO_ERROR;
	case DRV_XHCI_ISO_CANCELLED:
		return DRV_USB_ISO_CANCELLED;
	default:
		return DRV_USB_ISO_MISSED;
	}
}

/*
 * Takes an endpoint's finished requests, under active_lock: their packets'
 * results go to their URBs and the requests, with a terminal status, to
 * the completion list -- except the one of keep (a cancel's own URB, which
 * the USB core publishes), given back in *kept.
 */
static void
xhci_isoch_take_locked(
	struct xhci_controller *c,
	struct xhci_device *d,
	struct xhci_endpoint *ep,
	enum drv_usb_urb_status terminal,
	struct drv_usb_urb *keep,
	struct xhci_request **kept)
{
	struct drv_xhci_isoch_request done;
	struct xhci_request *r;
	size_t total;
	unsigned packet;
	unsigned before;
	int taken;

	/* Each finished request, in order. */
	for (;;) {
		taken = drv_xhci_isoch_take(ep->isoch, &done);
		if (!taken)
			return;

		/* Its packets' results, and their sum. */
		r = (struct xhci_request *)done.tag;
		total = 0U;
		for (packet = 0U; packet < done.count; packet++) {
			drv_usb_urb_iso_result_set(r->urb, packet, done.actual[packet], xhci_isoch_status(done.result[packet]));
			total += done.actual[packet];
		}

		/* The request's terminal status and length. */
		r->completion_actual = total;
		r->terminal_status = terminal;

		/* The cancel's own URB stays with the cancel. */
		if (keep != NULL && r->urb == keep) {
			*kept = r;
			continue;
		}

		/* Onto the completion list; the device's teardown waits for it. */
		before = atomic_raw_fetch_add_relaxed(&c->completion_busy, 1U);
		if (d->completions_busy == UINT_MAX || before == UINT_MAX)
			__builtin_trap();
		d->completions_busy++;
		r->completion_next = NULL;
		if (c->isoch_tail != NULL)
			c->isoch_tail->completion_next = r;
		else
			c->isoch_head = r;
		c->isoch_tail = r;
	}
}

/*
 * Applies a Transfer Event of an isochronous endpoint (transfer_claim,
 * event_lock held).  Returns 1 when the event was an isochronous
 * endpoint's, 0 for any other.
 */
static int
xhci_isoch_event_locked(
	struct xhci_controller *c,
	const struct xhci_trb *event)
{
	struct xhci_device *d;
	struct xhci_endpoint *ep;
	uint64_t pointer;
	uint32_t residual;
	unsigned long irq;
	unsigned slot;
	unsigned dci;
	unsigned code;
	unsigned index;
	unsigned flags;
	unsigned state;
	int pointed;
	int error;

	/* The endpoint the event names. */
	slot = event->control >> 24;
	dci = (event->control >> 16) & 31U;
	code = (event->status >> 24) & 0xffU;
	residual = event->status & 0x00ffffffU;
	if (dci == 0U || dci >= 32U)
		return 0;
	irq = spin_lock_irqsave(&c->active_lock);
	d = xhci_slot_device_locked(c, slot);
	if (d == NULL || d->endpoints[dci].isoch == NULL) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		return 0;
	}

	/* An isochronous endpoint's. */
	ep = &d->endpoints[dci];

	/* The TD its pointer names, if any. */
	pointer = xhci_event_pointer(event);
	index = 0U;
	error = xhci_isoch_slot(ep, pointer, &index);
	pointed = error == 0 && pointer != 0U;

	/* The bookkeeping's rules. */
	flags = drv_xhci_isoch_event(ep->isoch, code, pointed, index, residual);

	/* A babble or a transaction error: the context says whether it halted. */
	if ((flags & DRV_XHCI_ISOCH_CHECK_HALT) != 0U) {
		state = xhci_endpoint_state(c, d, dci);
		if (state == DRV_XHCI_ENDPOINT_HALTED) {
			drv_xhci_isoch_halted(ep->isoch);
			flags |= DRV_XHCI_ISOCH_WAKE;
		}
	}

	/* The worker's work: the skip wait's end, or the halt (woken after event_lock). */
	if ((flags & DRV_XHCI_ISOCH_WAKE) != 0U) {
		if (ep->isoch->state == DRV_XHCI_ISOCH_SKIP_WAIT)
			ep->isoch_deadline = clock_ticks() + kern_ms_to_ticks(XHCI_ISOCH_SKIP_MS);
		__atomic_store_n(&c->isoch_pending, 1U, __ATOMIC_RELEASE);
	}

	/* Finished requests to their callbacks. */
	if ((flags & DRV_XHCI_ISOCH_COMPLETE) != 0U)
		xhci_isoch_take_locked(c, d, ep, DRV_USB_URB_COMPLETE, NULL, NULL);
	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Succeeded: the event was this endpoint's. */
	return 1;
}

/* Completes one finished isochronous request: its packets' bytes in, its DMA back, its URB published. */
static void
xhci_isoch_finish(
	struct xhci_controller *c,
	struct xhci_request *r)
{
	struct xhci_device *d;
	struct drv_usb_urb *urb;
	enum drv_usb_urb_status terminal;
	enum drv_usb_iso_status status;
	uint8_t *buffer;
	size_t actual;
	size_t total;
	size_t offset;
	size_t length;
	unsigned count;
	unsigned packet;
	unsigned before;
	unsigned long irq;
	int error;

	/* What the request carries. */
	d = r->device;
	urb = r->urb;
	terminal = r->terminal_status;
	total = r->completion_actual;
	buffer = drv_usb_urb_buffer(urb);

	/* An IN transfer's packets, each from its place in the staging. */
	count = drv_usb_urb_iso_count(urb);
	if (r->input && buffer != NULL && buffer != r->staging) {
		for (packet = 0U; packet < count; packet++) {
			error = drv_usb_urb_iso_result(urb, packet, &actual, &status);
			if (error != 0 || actual == 0U)
				continue;
			error = drv_usb_urb_iso_packet(urb, packet, &offset, &length);
			if (error != 0)
				continue;
			kern_memcpy(buffer + offset, (const uint8_t *)r->staging + offset, actual);
		}
	}

	/* The DMA back before the callback, then the URB published (no log: counted by its class). */
	drv_usb_urb_set_hcd_data(urb, NULL);
	xhci_request_release(c, r);
	drv_usb_hcd_complete(&c->hcd, urb, terminal, total);

	/* The device's teardown may go on. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (d->completions_busy == 0)
		__builtin_trap();
	d->completions_busy--;
	spin_unlock_irqrestore(&c->active_lock, irq);

	/* And the controller's. */
	before = atomic_raw_fetch_add_release(&c->completion_busy, (unsigned)-1);
	if (before == 0)
		__builtin_trap();
}

/* Delivers the finished isochronous requests (from the IRQ, a command's poll, a cancel or the worker). */
static void
xhci_isoch_drain(
	struct xhci_controller *c)
{
	struct xhci_request *r;
	unsigned long irq;

	/* One dispatcher at a time. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (c->isoch_dispatch_busy) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		return;
	}

	/* This one. */
	c->isoch_dispatch_busy = 1U;

	/* Each request, outside the lock. */
	for (;;) {
		r = c->isoch_head;
		if (r == NULL) {
			c->isoch_tail = NULL;
			c->isoch_dispatch_busy = 0U;
			spin_unlock_irqrestore(&c->active_lock, irq);
			return;
		}

		/* Off the list. */
		c->isoch_head = r->completion_next;
		if (c->isoch_head == NULL)
			c->isoch_tail = NULL;
		r->completion_next = NULL;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Completed, then the next. */
		xhci_isoch_finish(c, r);
		irq = spin_lock_irqsave(&c->active_lock);
	}
}

/* Wakes the worker when an event left it work (called outside event_lock). */
static void
xhci_isoch_kick(
	struct xhci_controller *c)
{
	unsigned long irq;
	unsigned pending;

	/* Only when there is work; nothing else wakes the worker. */
	pending = __atomic_load_n(&c->isoch_pending, __ATOMIC_ACQUIRE);
	if (pending == 0U)
		return;

	/*
	 * Wakes a worker asleep on the published work.  The work was published
	 * before this hold of the lock, so a worker that checks it after the wake
	 * sees it, and one that checked it before is on the queue or refuses the
	 * sleep by the sequence.
	 */
	irq = spin_lock_irqsave(&c->isoch_lock);

	waitq_wake_all(&c->isoch_waitq);

	spin_unlock_irqrestore(&c->isoch_lock, irq);
}

/* Publishes work for the worker, or its stop, and wakes it. */
static void
xhci_isoch_wake(
	struct xhci_controller *c,
	int stop)
{
	unsigned long irq;

	/* The flag the worker reads, then the wake of a worker asleep on it. */
	irq = spin_lock_irqsave(&c->isoch_lock);

	if (stop)
		__atomic_store_n(&c->isoch_stopping, 1U, __ATOMIC_RELEASE);
	else
		__atomic_store_n(&c->isoch_pending, 1U, __ATOMIC_RELEASE);
	waitq_wake_all(&c->isoch_waitq);

	spin_unlock_irqrestore(&c->isoch_lock, irq);
}

/*
 * Sleeps the worker until work or its stop is published, or until the
 * deadline (0 is none).
 */
static void
xhci_isoch_wait(
	struct xhci_controller *c,
	uint64_t deadline)
{
	unsigned long irq;
	uint64_t observed;
	unsigned pending;
	unsigned stopping;
	int error;

	irq = spin_lock_irqsave(&c->isoch_lock);

	/* Sleeps while nothing is published; the wakers publish before they take this lock. */
	for (;;) {
		/* Ends the wait at published work or the stop. */
		pending = __atomic_load_n(&c->isoch_pending, __ATOMIC_ACQUIRE);
		stopping = __atomic_load_n(&c->isoch_stopping, __ATOMIC_ACQUIRE);
		if (pending != 0U || stopping != 0U)
			break;

		/* Sleeps past no wake: one after the sequence was read refuses the sleep. */
		observed = waitq_sequence(&c->isoch_waitq);
		error = waitq_sleep(&c->isoch_waitq, &c->isoch_lock, observed, deadline, 0);

		/* Ends the wait at the deadline. */
		if (error == ETIMEDOUT)
			break;
	}

	spin_unlock_irqrestore(&c->isoch_lock, irq);
}

/* Finds the DMA address of a request's bytes from offset, which must lie in one segment; 0 or EINVAL. */
static int
xhci_isoch_address(
	const struct xhci_request *r,
	size_t offset,
	size_t length,
	uint64_t *address)
{
	struct drv_dma_segment segment;
	size_t start;
	unsigned count;
	unsigned index;
	int error;

	/* A contiguous buffer. */
	if (r->vector == NULL) {
		*address = r->bounce.device_address + offset;
		return 0;
	}

	/* A vector: the segment holding the whole packet. */
	start = 0U;
	count = drv_dma_vector_count(r->vector);
	for (index = 0U; index < count; index++) {
		error = drv_dma_vector_segment(r->vector, index, &segment);
		if (error != 0)
			return EINVAL;
		if (offset >= start && offset - start + length <= segment.length) {
			*address = segment.address + (offset - start);
			return 0;
		}

		/* The next segment starts after it. */
		start += segment.length;
	}

	/* Across segments. */
	return EINVAL;
}

/*
 * Queues an isochronous URB (xhci_urb_enqueue, inside the submission
 * gate, which this leaves): a TD (one Isoch TRB) for each packet, Start
 * Isoch ASAP, IOC on each and BEI on all but every eighth and the last.
 * A packet is one interval's data: up to Max Packet Size x (the extra
 * transactions + 1) bytes on a high-bandwidth endpoint, with the TD's
 * burst counts in its TRB.
 */
static int
xhci_isoch_enqueue(
	struct xhci_controller *c,
	struct drv_usb_hcd *h,
	struct xhci_device *d,
	struct xhci_endpoint *ep,
	unsigned dci,
	struct drv_usb_urb *u)
{
	uint32_t lengths[DRV_XHCI_ISOCH_PACKETS_MAX];
	uint64_t addresses[DRV_XHCI_ISOCH_PACKETS_MAX];
	struct xhci_request *r;
	void *buffer;
	uint32_t control;
	size_t length;
	size_t offset;
	size_t packet_length;
	unsigned maximum;
	unsigned size;
	unsigned burst;
	unsigned count;
	unsigned packet;
	unsigned first;
	unsigned state;
	unsigned long irq;
	int bei;
	int e;

	/* Its packets: at most a FIFO entry's, none over the endpoint's interval payload. */
	count = drv_usb_urb_iso_count(u);
	size = drv_usb_endpoint_max_packet_size(drv_usb_urb_endpoint(u));
	burst = (size >> 11) & 3U;
	maximum = (size & 0x7ffU) * (burst + 1U);
	length = drv_usb_urb_length(u);
	if (count == 0U || count > DRV_XHCI_ISOCH_PACKETS_MAX || maximum == 0U) {
		xhci_submission_leave(c);
		return EINVAL;
	}

	/* Each packet's length. */
	for (packet = 0U; packet < count; packet++) {
		e = drv_usb_urb_iso_packet(u, packet, &offset, &packet_length);
		if (e != 0 || packet_length > maximum) {
			xhci_submission_leave(c);
			return EINVAL;
		}

		/* Its TD's length. */
		lengths[packet] = (uint32_t)packet_length;
	}

	/* The request and its DMA (the URB's reserve when it has one). */
	r = xhci_request_alloc(c, h, length, drv_usb_urb_flags(u), u, &e);
	if (r == NULL) {
		xhci_submission_leave(c);
		return e;
	}

	/* What the request is. */
	r->urb = u;
	r->device = d;
	r->endpoint = ep;
	r->ring = &ep->ring;
	r->length = length;
	r->input = drv_usb_endpoint_is_input(drv_usb_urb_endpoint(u));
	r->slot = d->slot;
	r->dci = dci;
	r->port = drv_usb_device_port(drv_usb_urb_device(u));
	r->isoch = 1U;

	/* OUT data into the staging. */
	buffer = drv_usb_urb_buffer(u);
	if (!r->input && length != 0U && r->staging != buffer) {
		kern_memcpy(r->staging, buffer, length);
		io_stats_record(IO_XHCI_BOUNCE_COPY, length);
	}

	/* Each packet's DMA address, within one segment and not across 64 KiB. */
	for (packet = 0U; packet < count; packet++) {
		(void)drv_usb_urb_iso_packet(u, packet, &offset, &packet_length);
		e = xhci_isoch_address(r, offset, packet_length, &addresses[packet]);
		if (e == 0 && (addresses[packet] & 0xffffU) + packet_length > 0x10000U)
			e = EINVAL;
		if (e != 0) {
			xhci_request_release(c, r);
			xhci_submission_leave(c);
			return e;
		}
	}

	/* Admission, under the lock the events take. */
	irq = spin_lock_irqsave(&c->active_lock);
	if (!ep->enabled || ep->isoch == NULL || d->quiescing || c->controller_stopping) {
		e = ENODEV;
	} else if (c->suspend_state != XHCI_SUSPEND_NONE) {
		/* A suspend is under way. */
		e = EBUSY;
	} else {
		/* A halted endpoint is the worker's first (B-R3). */
		state = xhci_endpoint_state(c, d, dci);
		if (state == DRV_XHCI_ENDPOINT_HALTED) {
			drv_xhci_isoch_halted(ep->isoch);
			__atomic_store_n(&c->isoch_pending, 1U, __ATOMIC_RELEASE);
			e = EBUSY;
		} else {
			e = drv_xhci_isoch_enqueue(ep->isoch, (uintptr_t)r, count, lengths, &first);
		}
	}

	/* Refused: the request goes back. */
	if (e != 0) {
		spin_unlock_irqrestore(&c->active_lock, irq);
		xhci_request_release(c, r);
		xhci_isoch_kick(c);
		xhci_submission_leave(c);
		return e;
	}

	/* The bookkeeping's slots are the ring's. */
	if (first != ep->ring.enqueue)
		__builtin_trap();

	/* One Isoch TRB a packet. */
	for (packet = 0U; packet < count; packet++) {
		control = XHCI_TRB_TYPE(XHCI_TRB_ISOCH) | XHCI_TRB_IOC | XHCI_TRB_SIA;

		/* Adds the TD's burst counts, which a controller older than xHCI 1.0 lacks. */
		control |= drv_xhci_isoch_burst_bits(c->version, size & 0x7ffU,
		    burst, lengths[packet]);
		if (r->input)
			control |= XHCI_TRB_ISP;
		bei = drv_xhci_isoch_bei(packet, count);
		if (bei)
			control |= XHCI_TRB_BEI;
		(void)ring_push(&ep->ring, addresses[packet], lengths[packet], control);
	}

	/* The URB knows its request. */
	drv_usb_urb_set_hcd_data(u, r);

	/* Rung, unless a suspend holds the endpoints (it rings them when it ends). */
	if (c->suspend_state == XHCI_SUSPEND_NONE)
		xhci_ring_doorbell(c, d->slot, dci);
	spin_unlock_irqrestore(&c->active_lock, irq);
	xhci_submission_leave(c);

	/* Succeeded: queued. */
	return 0;
}

/*
 * Brings an isochronous endpoint to a stop with the commands its context
 * state allows, read again after each (a Context State Error, 19, makes it
 * read again rather than fail): Stop Endpoint when it runs, Reset Endpoint
 * when it halted, and, when empty is set, Set TR Dequeue to the producer
 * once it stopped.  Returns 0, or the error that leaves the endpoint
 * retained.
 */
static int
xhci_isoch_quiet(
	struct xhci_controller *c,
	struct xhci_device *d,
	struct xhci_endpoint *ep,
	unsigned dci,
	int empty)
{
	enum drv_xhci_cancel_action action;
	enum drv_xhci_cancel_action previous_action;
	unsigned previous_state;
	unsigned completion;
	unsigned attempt;
	unsigned state;
	int error;

	/* Each command the state allows, until the endpoint is where it is wanted. */
	previous_action = DRV_XHCI_CANCEL_QUIESCE_CONTROLLER;
	previous_state = UINT_MAX;
	error = EIO;
	for (attempt = 0U; attempt < 8U; attempt++) {
		state = xhci_endpoint_state(c, d, dci);
		action = drv_xhci_cancel_action((enum drv_xhci_endpoint_state)state, c->dma_quiesced != 0);

		/* The same state and action again: the command does not change it. */
		if (attempt != 0U && state == previous_state && action == previous_action)
			return EIO;
		previous_state = state;
		previous_action = action;
		completion = 0U;

		/* The command for the state. */
		switch (action) {
		case DRV_XHCI_CANCEL_COMPLETE:
			return 0;
		case DRV_XHCI_CANCEL_STOP_ENDPOINT:
			error = command_ex(c, 0, 0, XHCI_TRB_TYPE(15) | (dci << 16) | XHCI_TRB_SLOT(d->slot), NULL, &completion);
			break;
		case DRV_XHCI_CANCEL_RESET_ENDPOINT:
			error = command_ex(c, 0, 0, XHCI_TRB_TYPE(14) | (dci << 16) | XHCI_TRB_SLOT(d->slot), NULL, &completion);
			break;
		case DRV_XHCI_CANCEL_SET_TR_DEQUEUE:
			if (!empty)
				return 0;
			error = xhci_endpoint_dequeue_all(c, d, ep, dci, &completion);
			if (error == 0)
				return 0;
			break;
		default:
			return EIO;
		}

		/* A failure other than a Context State Error ends it. */
		if (error != 0 && completion != 19U)
			return error;
	}

	/* The state never settled. */
	return EIO;
}

/* Reads where a stopped endpoint's TR Dequeue Pointer is, as a ring slot; 0 or EIO. */
static int
xhci_isoch_dequeue_slot(
	struct xhci_controller *c,
	struct xhci_device *d,
	struct xhci_endpoint *ep,
	unsigned dci,
	unsigned *slot)
{
	volatile uint32_t *context;
	uint64_t pointer;
	int error;

	/* The output context's dequeue pointer (dwords 2 and 3, the low four bits flags). */
	if (d->output_context.address == NULL)
		return EIO;
	context = (volatile uint32_t *)((uint8_t *)d->output_context.address + (size_t)dci * c->context_size);
	kern_io_read_barrier();
	pointer = (uint64_t)context[2] | ((uint64_t)context[3] << 32);
	pointer &= ~(uint64_t)0xfU;

	/* As a slot of the ring. */
	error = xhci_isoch_slot(ep, pointer, slot);
	if (error != 0)
		return EIO;

	/* Succeeded: the slot. */
	return 0;
}

/* Tells whether a URB's request is in an endpoint's FIFO, under active_lock. */
static int
xhci_isoch_queued_locked(
	const struct xhci_endpoint *ep,
	const struct drv_usb_urb *u)
{
	const struct drv_xhci_isoch *isoch;
	const struct xhci_request *r;
	unsigned position;

	/* Each queued request. */
	isoch = ep->isoch;
	for (position = 0U; position < isoch->queued; position++) {
		r = (const struct xhci_request *)isoch->requests[(isoch->head + position) % DRV_XHCI_ISOCH_QUEUE_MAX].tag;
		if (r->urb == u)
			return 1;
	}

	/* Not there. */
	return 0;
}

/*
 * Cancels every URB of an isochronous endpoint: owns the
 * endpoint (waiting for the worker's command), stops it and empties its
 * ring, and ends the TDs without a result CANCELLED.  keep, the URB a
 * cancel was asked for, is left to the USB core to publish (0); the
 * others complete with terminal before this returns.  EALREADY when
 * another cancel is under way or keep was no longer queued (the endpoint
 * is emptied all the same), EBUSY when nothing is queued, or EIO when the
 * endpoint is retained.
 */
static int
xhci_isoch_cancel(
	struct xhci_controller *c,
	struct xhci_device *d,
	struct xhci_endpoint *ep,
	unsigned dci,
	struct drv_usb_urb *keep,
	enum drv_usb_urb_status terminal)
{
	struct xhci_request *kept;
	uint64_t started;
	uint64_t waited;
	uint64_t bound;
	unsigned long irq;
	int absent;
	int error;

	/* Owns the endpoint, waiting while the worker holds it. */
	started = clock_ticks();
	absent = 0;
	for (;;) {
		irq = spin_lock_irqsave(&c->active_lock);
		if (ep->isoch == NULL) {
			spin_unlock_irqrestore(&c->active_lock, irq);
			return EBUSY;
		}

		/* A URB already finished: its completion is under way. */
		if (keep != NULL) {
			absent = !xhci_isoch_queued_locked(ep, keep);
			if (absent && ep->isoch->queued == 0U) {
				spin_unlock_irqrestore(&c->active_lock, irq);
				return EBUSY;
			}
		}

		/* The cancel's ownership. */
		error = drv_xhci_isoch_begin(ep->isoch, DRV_XHCI_ISOCH_CANCELLING);
		if (error == 0) {
			c->isoch_working++;
			spin_unlock_irqrestore(&c->active_lock, irq);
			break;
		}

		/* Not now. */
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Another cancel, or a retained endpoint. */
		if (error != EBUSY)
			return error;

		/* The worker's command: sleep a tick, never spin. */
		waited = clock_ticks() - started;
		bound = kern_ms_to_ticks(XHCI_WAIT_MS * 6U);
		if (waited >= bound)
			return EBUSY;
		xhci_sleep_ms(1U);
	}

	/* Stopped, the ring emptied. */
	error = xhci_isoch_quiet(c, d, ep, dci, 1);

	/* The TDs ended, or the endpoint retained with them. */
	kept = NULL;
	irq = spin_lock_irqsave(&c->active_lock);
	if (error != 0 && !c->dma_quiesced) {
		drv_xhci_isoch_retain(ep->isoch);
	} else if (error != 0) {
		/* The controller's DMA was quiesced meanwhile: its drain ended the TDs. */
		(void)drv_xhci_isoch_flush(ep->isoch, DRV_XHCI_ISO_CANCELLED);
		xhci_isoch_take_locked(c, d, ep, DRV_USB_URB_DISCONNECTED, keep, &kept);
		error = 0;
	} else {
		(void)drv_xhci_isoch_flush(ep->isoch, DRV_XHCI_ISO_CANCELLED);
		xhci_isoch_take_locked(c, d, ep, terminal, keep, &kept);
	}

	/* The ownership ends. */
	c->isoch_working--;
	spin_unlock_irqrestore(&c->active_lock, irq);

	/* A failed command keeps the TDs and their DMA. */
	if (error != 0) {
		kern_logf("xhci: slot %u isochronous endpoint %u cancel failed (%d); requests and DMA retained\n", d->slot, dci, error);
		return EIO;
	}

	/* The others' callbacks before this returns. */
	xhci_isoch_drain(c);

	/* The asked URB's request goes; the USB core publishes it. */
	if (kept != NULL) {
		drv_usb_urb_set_hcd_data(keep, NULL);
		xhci_request_release(c, kept);
		return 0;
	}

	/* Succeeded: emptied (the asked URB had already finished). */
	if (keep != NULL && absent)
		return EALREADY;
	return 0;
}

/*
 * Does the worker's work: an endpoint whose skip wait ran out is stopped
 * and its TDs before the stop are ended MISSED; a halted one is reset and
 * its TDs ended in error.  Each endpoint is found again under the lock;
 * owning it keeps its device from being released meanwhile.  Returns the
 * tick the earliest skip wait still running ends at, which no event
 * announces, or 0 when none runs (then only an event or the resume brings
 * more work).
 */
static uint64_t
xhci_isoch_work(
	struct xhci_controller *c)
{
	struct xhci_device *d;
	struct xhci_endpoint *ep;
	enum drv_xhci_isoch_state owner;
	const char *stage;
	uint64_t earliest;
	uint64_t now;
	unsigned long irq;
	unsigned flags;
	unsigned slot;
	unsigned dci;
	int found;
	int error;

	/* One endpoint's work at a time, until none has any. */
	for (;;) {
		/*
		 * An endpoint with work, unless the controller sleeps or stops (the
		 * resume wakes the worker again; a stop ends it).
		 */
		found = 0;
		owner = DRV_XHCI_ISOCH_NORMAL;
		dci = 0U;
		ep = NULL;
		earliest = 0U;
		irq = spin_lock_irqsave(&c->active_lock);
		if (c->suspend_state != XHCI_SUSPEND_NONE || c->controller_stopping || c->dma_quiesced) {
			spin_unlock_irqrestore(&c->active_lock, irq);
			return 0U;
		}

		/* Each device that is not going away, each of its isochronous endpoints. */
		now = clock_ticks();
		for (d = c->devices; d != NULL && !found; d = d->next) {
			if (d->quiescing || d->slot_disabled)
				continue;
			for (dci = 1U; dci < 32U; dci++) {
				ep = &d->endpoints[dci];
				if (!ep->enabled || ep->isoch == NULL)
					continue;

				/* A halt, or a skip wait whose time is up; a skip wait still running gives the wait its end. */
				if (ep->isoch->state == DRV_XHCI_ISOCH_HALT_PENDING) {
					owner = DRV_XHCI_ISOCH_RECOVERING;
				} else if (ep->isoch->state == DRV_XHCI_ISOCH_SKIP_WAIT && now >= ep->isoch_deadline) {
					owner = DRV_XHCI_ISOCH_STOPPING;
				} else if (ep->isoch->state == DRV_XHCI_ISOCH_SKIP_WAIT) {
					if (earliest == 0U || ep->isoch_deadline < earliest)
						earliest = ep->isoch_deadline;
					continue;
				} else {
					continue;
				}

				/* Owned. */
				error = drv_xhci_isoch_begin(ep->isoch, owner);
				if (error == 0) {
					found = 1;
					break;
				}
			}

			/* The first found is done first. */
			if (found)
				break;
		}

		/* Nothing to do now: the earliest skip wait's end, if any. */
		if (!found) {
			spin_unlock_irqrestore(&c->active_lock, irq);
			return earliest;
		}

		/* Working (the suspend and the quiesce wait). */
		c->isoch_working++;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* The commands: a stop, or a reset and the ring emptied. */
		slot = 0U;
		if (owner == DRV_XHCI_ISOCH_STOPPING) {
			error = xhci_isoch_quiet(c, d, ep, dci, 0);
			if (error == 0)
				error = xhci_isoch_dequeue_slot(c, d, ep, dci, &slot);
		} else {
			error = xhci_isoch_quiet(c, d, ep, dci, 1);
		}

		/* The TDs ended as the rules say, or the endpoint retained. */
		irq = spin_lock_irqsave(&c->active_lock);
		if (error != 0 && c->dma_quiesced) {
			/* The controller's DMA was quiesced meanwhile: its drain ends the TDs. */
			(void)drv_xhci_isoch_flush(ep->isoch, DRV_XHCI_ISO_CANCELLED);
			xhci_isoch_take_locked(c, d, ep, DRV_USB_URB_DISCONNECTED, NULL, NULL);
			error = 0;
		} else if (error != 0) {
			drv_xhci_isoch_retain(ep->isoch);
		} else if (owner == DRV_XHCI_ISOCH_STOPPING) {
			flags = drv_xhci_isoch_stop_done(ep->isoch, slot);
			if ((flags & DRV_XHCI_ISOCH_COMPLETE) != 0U)
				xhci_isoch_take_locked(c, d, ep, DRV_USB_URB_COMPLETE, NULL, NULL);
			if ((flags & DRV_XHCI_ISOCH_RING) != 0U && c->suspend_state == XHCI_SUSPEND_NONE)
				xhci_ring_doorbell(c, d->slot, dci);
		} else {
			(void)drv_xhci_isoch_flush(ep->isoch, DRV_XHCI_ISO_ERROR);
			xhci_isoch_take_locked(c, d, ep, DRV_USB_URB_IO_ERROR, NULL, NULL);
		}

		/* Done working. */
		c->isoch_working--;
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Said once; the callbacks. */
		if (error != 0) {
			stage = "recovery";
			if (owner == DRV_XHCI_ISOCH_STOPPING)
				stage = "stop";
			kern_logf("xhci: slot %u isochronous endpoint %u %s failed (%d); requests and DMA retained\n", d->slot, dci, stage, error);
		}

		/* The callbacks. */
		xhci_isoch_drain(c);
	}
}

/*
 * Runs the retries of the bulk and interrupt endpoints that a Transaction
 * Error halted: the endpoint is reset with Transfer State Preserve set and
 * rung, so the head TD runs again from where it stopped.  The host keeps
 * its data toggle and sequence, which the device never changed, so the two
 * stay equal; the class driver sees nothing.  A retry that cannot be run
 * (the link is down, the command failed) ends the request as a halt
 * instead, which the class driver clears with the device and the host
 * controller reset as a pair.
 *
 * The worker holds an endpoint (recovering) only while its command runs,
 * and none while a retry waits, so a device that goes away is not kept
 * waiting.  A retry that waits across a suspend is run after the resume.
 * Returns the tick the worker is wanted again at, or 0 when only an event
 * brings more work.
 */
static uint64_t
xhci_retry_work(
	struct xhci_controller *c)
{
	struct xhci_device *d;
	struct xhci_endpoint *ep;
	struct xhci_request *head;
	enum drv_xhci_retry_port port;
	enum drv_xhci_endpoint_state state;
	const char *reason;
	uint64_t earliest;
	uint64_t now;
	uint32_t portsc;
	unsigned long irq;
	unsigned completion;
	unsigned retries;
	unsigned busy;
	unsigned dci;
	unsigned slot;
	unsigned gated;
	unsigned halted;
	unsigned may_run;
	int found;
	int hard;
	int error;

	/* One endpoint's retry at a time, until none is owed. */
	earliest = 0U;
	for (;;) {
		/* Finds an endpoint whose retry may run now. */
		found = 0;
		d = NULL;
		ep = NULL;
		head = NULL;
		dci = 0U;
		irq = spin_lock_irqsave(&c->active_lock);
		now = clock_ticks();
		gated = c->suspend_state == XHCI_SUSPEND_GATED ? 1U : 0U;
		halted = c->suspend_state == XHCI_SUSPEND_HALTED ? 1U : 0U;
		may_run = (unsigned)drv_xhci_retry_may_run(gated, halted,
							   c->suspend_retry_open);

		/* Each device that is not going away, each of its endpoints. */
		for (d = c->devices; d != NULL && !found; d = d->next) {
			for (dci = 2U; dci < 32U; dci++) {
				ep = &d->endpoints[dci];
				if (!ep->retry_pending)
					continue;

				/* A suspend holds the retries back until its resume or its wait for idle. */
				if (!may_run)
					continue;

				/* A device or controller being stopped is not retried; the cancel ends the request. */
				if (d->quiescing || d->slot_disabled ||
				    c->controller_stopping || c->dma_quiesced ||
				    !ep->enabled || ep->active == NULL ||
				    ep->active->cancelling != 0) {
					ep->retry_pending = 0;
					continue;
				}

				/* Another owner builds a TD or resets the endpoint: look again at the next tick. */
				if (ep->recovering != 0) {
					if (earliest == 0U || now + 1U < earliest)
						earliest = now + 1U;
					continue;
				}

				/* Owned: the hold keeps the endpoint's other owners out while the command runs. */
				if (ep->recovering == UINT_MAX ||
				    c->endpoint_recoveries_busy == UINT_MAX)
					__builtin_trap();
				ep->retry_pending = 0;
				ep->recovering++;
				c->endpoint_recoveries_busy++;
				head = ep->active;
				found = 1;
				break;
			}

			/* The first found is done first. */
			if (found)
				break;
		}

		/* Nothing owed now. */
		spin_unlock_irqrestore(&c->active_lock, irq);
		if (!found)
			return earliest;

		/* Looks at the port the device hangs from before a command is spent on it. */
		slot = d->slot;
		hard = 0;
		reason = NULL;
		if (d->root_port == 0U) {
			port = DRV_XHCI_RETRY_PORT_BROKEN;
		} else {
			portsc = rd32(c->operational, XHCI_PORTSC(d->root_port - 1U));
			port = drv_xhci_retry_port(portsc, (unsigned)xhci_port_forced(c, d->root_port - 1U));
		}

		/* Chooses what to do with the port's answer. */
		if (port == DRV_XHCI_RETRY_PORT_GONE) {
			reason = "the port lost the device";
		} else if (port == DRV_XHCI_RETRY_PORT_BROKEN) {
			reason = "the port link is down";
			hard = 1;
		}

		/* Resets the endpoint with the transfer state preserved. */
		if (reason == NULL) {
			completion = 0U;
			error = command_ex(c, 0, 0,
					   drv_xhci_reset_endpoint_control(slot, dci, 1U),
					   NULL, &completion);

			/* A command that raced the endpoint's own state change is judged by the state it left. */
			if (error != 0) {
				state = (enum drv_xhci_endpoint_state)xhci_endpoint_state(c, d, dci);
				if (state != DRV_XHCI_ENDPOINT_STOPPED &&
				    state != DRV_XHCI_ENDPOINT_RUNNING) {
					reason = "Reset Endpoint failed";
					hard = 1;
				}
			}
		}

		/* Rings the endpoint, or ends the request as a halt, or leaves the request for the core's cancel. */
		irq = spin_lock_irqsave(&c->active_lock);
		retries = ep->transaction_errors;
		if (ep->active != head || head->cancelling != 0 ||
		    d->quiescing || c->controller_stopping || c->dma_quiesced) {
			/* The request was cancelled or the device goes: the cancel handles the endpoint. */
			reason = NULL;
			hard = 0;
		} else if (hard) {
			/* Ends the request with the error it was run again for, as a halt. */
			ep->transaction_errors = 0;
			xhci_request_finish_locked(c, head, DRV_XHCI_COMPLETION_TRANSACTION,
						   head->length, 0U);
		} else if (reason == NULL) {
			/* Runs the TD again, unless a suspend started that does not wait for it. */
			gated = c->suspend_state == XHCI_SUSPEND_GATED ? 1U : 0U;
			halted = c->suspend_state == XHCI_SUSPEND_HALTED ? 1U : 0U;
			may_run = (unsigned)drv_xhci_retry_may_run(gated, halted,
								   c->suspend_retry_open);
			if (may_run && ep->maximum_stream_id == 0)
				xhci_ring_doorbell(c, slot, dci);
		}
		xhci_recovery_leave_locked(c, ep);
		spin_unlock_irqrestore(&c->active_lock, irq);

		/* Says why a retry was not run. */
		if (reason != NULL) {
			if (hard) {
				kern_logf("xhci: slot %u endpoint %u halted "
					  "(completion %u, %u retries); the driver "
					  "clears it (%s)\n",
					  slot, dci,
					  DRV_XHCI_COMPLETION_TRANSACTION,
					  retries, reason);
			} else {
				kern_logf("xhci: slot %u endpoint %u not retried: %s\n",
					  slot, dci, reason);
			}
		}

		/* Hands what the halt ended to the class driver, unless a command's end does it. */
		if (hard) {
			busy = __atomic_load_n(&c->command_busy, __ATOMIC_ACQUIRE);
			if (busy == 0U)
				xhci_completion_drain(c);
		}
	}
}

/*
 * The isochronous worker's thread (default priority).  It also runs the
 * retries of the bulk and interrupt endpoints that a Transaction Error
 * halted (xhci_retry_work), because a command cannot be issued from the
 * interrupt.
 *
 * Its work is announced by events: a halt (the Transfer Event, or a
 * submission that finds the endpoint halted) and the start of a skip wait
 * publish it and wake the worker, and the resume wakes it for what the
 * suspend left.  Only a skip wait's end comes with no event, so the sleep
 * has a deadline only while a skip wait runs; otherwise it has none, and
 * a controller whose isochronous endpoints are all closed or idle never
 * wakes the worker.  The transfers' completions do not pass through it:
 * the interrupt delivers them and their callbacks submit again.
 */
static void
xhci_isoch_worker(
	void *argument)
{
	struct xhci_controller *c;
	uint64_t deadline;
	uint64_t retry_deadline;
	unsigned stopping;

	/* Until it is stopped: the work, then a sleep until more is published. */
	c = argument;
	for (;;) {
		/* Leaves at the stop, before taking the next work. */
		stopping = __atomic_load_n(&c->isoch_stopping, __ATOMIC_ACQUIRE);
		if (stopping)
			return;

		/* Takes the published work: one pass sees every endpoint. */
		(void)__atomic_exchange_n(&c->isoch_pending, 0U, __ATOMIC_ACQ_REL);
		retry_deadline = xhci_retry_work(c);
		deadline = xhci_isoch_work(c);

		/* The sleep ends at the earlier of the two wanted times. */
		if (retry_deadline != 0U &&
		    (deadline == 0U || retry_deadline < deadline))
			deadline = retry_deadline;

		/* Sleeps until more work, the stop, or the earliest skip wait's end. */
		xhci_isoch_wait(c, deadline);
	}
}

/* Starts the isochronous worker; 0 or an error. */
static int
xhci_isoch_worker_start(
	struct xhci_controller *c)
{
	struct thread *worker;
	int error;

	/* A thread of the default priority. */
	c->isoch_stopping = 0U;
	c->isoch_pending = 0U;
	error = kthread_create(xhci_isoch_worker, c, SCHED_PRIORITY_DEFAULT, &worker);
	if (error != 0)
		return error;
	c->isoch_worker = worker;
	thread_start(worker);

	/* Succeeded: running. */
	return 0;
}

/* Stops the isochronous worker and waits for it (before the DMA is quiesced or the devices forgotten). */
static void
xhci_isoch_worker_stop(
	struct xhci_controller *c)
{
	struct thread *worker;

	/* None running. */
	worker = c->isoch_worker;
	if (worker == NULL)
		return;

	/* Told, woken, and waited for. */
	c->isoch_worker = NULL;
	xhci_isoch_wake(c, 1);
	kern_thread_wait_exit(worker);
	(void)thread_wait(worker, NULL);

	/* A later isochronous endpoint starts another. */
	__atomic_store_n(&c->isoch_worker_made, 0U, __ATOMIC_RELEASE);
}

/* Tells whether an endpoint's isochronous FIFO holds requests or an owner, under active_lock. */
static int
xhci_isoch_busy_locked(
	const struct xhci_endpoint *ep)
{
	/* Not isochronous. */
	if (ep->isoch == NULL)
		return 0;

	/* Requests queued, or an owner at work. */
	if (ep->isoch->queued != 0U)
		return 1;
	if (ep->isoch->state != DRV_XHCI_ISOCH_NORMAL && ep->isoch->state != DRV_XHCI_ISOCH_SKIP_WAIT)
		return 1;

	/* Idle. */
	return 0;
}

/*
 * Ends every isochronous request of the controller after its DMA was
 * quiesced (xhci_controller_drain_requests), retained ones included: each
 * DISCONNECTED.
 */
static void
xhci_isoch_drain_controller(
	struct xhci_controller *c)
{
	struct xhci_device *d;
	struct xhci_endpoint *ep;
	unsigned long irq;
	unsigned dci;

	/* Every endpoint's FIFO, whatever its state. */
	irq = spin_lock_irqsave(&c->active_lock);
	for (d = c->devices; d != NULL; d = d->next) {
		for (dci = 1U; dci < 32U; dci++) {
			ep = &d->endpoints[dci];
			if (ep->isoch == NULL || ep->isoch->queued == 0U)
				continue;
			(void)drv_xhci_isoch_flush(ep->isoch, DRV_XHCI_ISO_CANCELLED);
			xhci_isoch_take_locked(c, d, ep, DRV_USB_URB_DISCONNECTED, NULL, NULL);
		}
	}

	/* Taken. */
	spin_unlock_irqrestore(&c->active_lock, irq);

	/* Their callbacks. */
	xhci_isoch_drain(c);
}

/* Tells whether any isochronous endpoint of the controller streams, under active_lock. */
static bool
xhci_transfer_busy_isoch_locked(
	struct xhci_controller *c)
{
	struct xhci_device *device;
	unsigned dci;
	int busy;

	/* Every endpoint of every device. */
	for (device = c->devices; device != NULL; device = device->next) {
		for (dci = 1U; dci < 32U; dci++) {
			busy = xhci_isoch_busy_locked(&device->endpoints[dci]);
			if (busy)
				return true;
		}
	}

	/* None. */
	return false;
}

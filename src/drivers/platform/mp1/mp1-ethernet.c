/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Ethernet MAC of the Moonphaser SoC v1 (mp1).
 *
 * The MAC moves frames between memory and the wire through one ring of
 * 16-byte descriptors in each direction, 256 in each, and the driver
 * publishes it as the network interface en0.  A transmitted frame is copied
 * into one of 64 transmit buffers, and a short one is padded to 60 bytes; a
 * received frame is copied out of its descriptor's buffer into a network
 * packet.  One receive descriptor is always kept back, so the ring's tail
 * never meets its head.  No checksum, segmentation or VLAN offload is used.
 *
 * Five properties of this MAC shape the driver:
 *
 *   - The driver never resets it, neither by the SoC's block reset nor by
 *     its own SW_RESET; only the boot loader does, before there is a kernel.
 *     A register access to a block held in reset stops the CPU, and a reset
 *     in the middle of a DMA can stop the writes of the whole system.  To
 *     stop the MAC, TX_EN and RX_EN are cleared and its two BUSY bits are
 *     waited for; after that it starts no new DMA.
 *   - Its ring heads go back to 0 only on a reset, so every start reads the
 *     heads and builds the rings from there.
 *   - It is told to keep the frame check sequence in memory, and the driver
 *     checks it again in software, so that a frame damaged on its way into
 *     memory is never passed on as good.
 *   - It cuts a frame at the descriptor's length, so the buffers are 2048
 *     bytes on 2048-byte boundaries.
 *   - It raises a transmit or receive interrupt only for a descriptor that
 *     asks for one, so every descriptor asks.
 *
 * The rings and buffers are coherent DMA memory, which is an uncached view
 * where the DMA does not see the CPU's caches; a machine that cannot make one
 * gets no interface.  The PHY's management bus is not wired to the chip, so
 * the link is taken as always up at 1000 Mbps full duplex.
 *
 * The lock order is the transition mutex and then the spinlock.  The
 * interrupt clears the MAC's status and holds the frame interrupts off until
 * the network worker has drained the rings.  A service thread wakes the
 * worker every 20 ms, so a lost interrupt only delays a frame, and restarts
 * a MAC that reports a DMA error, moves its head past the frames on the ring
 * or stops sending; without that thread the interface is not published.
 */

#include <drivers/platform/mp1/mp1-ethernet.h>

#include <drivers/generic/dma.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/net/packet-buf.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/random.h>
#include <drivers/kapi/sched-priority.h>
#include <drivers/kapi/thread.h>
#include <uapi/errno.h>

#include <stdbool.h>

/*
 * The MAC's registers, offsets from the node's reg.  Every register is 32 bits
 * wide and is read and written whole.
 *
 * Values referenced: Lumiere GPU aa6d37ee rtl/soc/mp1/eth/mp_eth_gmii.v
 * (the register write and read cases)
 */
#define MP1_ETHERNET_CONTROL		0x00U
#define MP1_ETHERNET_STATUS		0x04U
#define MP1_ETHERNET_IRQ_STATUS		0x08U
#define MP1_ETHERNET_IRQ_ENABLE		0x0cU
#define MP1_ETHERNET_MAC_LOW		0x10U
#define MP1_ETHERNET_MAC_HIGH		0x14U
#define MP1_ETHERNET_TX_BASE_LOW	0x18U
#define MP1_ETHERNET_TX_BASE_HIGH	0x1cU
#define MP1_ETHERNET_TX_LENGTH		0x20U
#define MP1_ETHERNET_TX_HEAD		0x24U
#define MP1_ETHERNET_TX_TAIL		0x28U
#define MP1_ETHERNET_RX_BASE_LOW	0x2cU
#define MP1_ETHERNET_RX_BASE_HIGH	0x30U
#define MP1_ETHERNET_RX_LENGTH		0x34U
#define MP1_ETHERNET_RX_HEAD		0x38U
#define MP1_ETHERNET_RX_TAIL		0x3cU

/*
 * The MAC's read-only counters, which only the logs read: the frames sent and
 * received, the received frames with a bad CRC and the frames thrown away.
 *
 * Values referenced: Lumiere GPU aa6d37ee rtl/soc/mp1/eth/mp_eth_gmii.v
 * (the register read cases)
 */
#define MP1_ETHERNET_TX_COUNT		0x50U
#define MP1_ETHERNET_RX_COUNT		0x54U
#define MP1_ETHERNET_RX_CRC_ERRORS	0x58U
#define MP1_ETHERNET_RX_DROPS		0x5cU

/* The end of the registers used, which the node's reg must cover. */
#define MP1_ETHERNET_REGISTERS_END	0x60U

/*
 * The only two values the control register is ever given.  Both keep the
 * transmit CRC and padding, the dropping of frames with a bad CRC and the PHY
 * out of reset (bits 3, 4, 5 and 7) and leave the frame check sequence on the
 * received frames (bit 6 clear); running adds TX_EN and RX_EN (bits 0 and 1).
 * The software reset (bit 15) is never set.
 *
 * Values referenced: Lumiere GPU aa6d37ee rtl/soc/mp1/eth/mp_eth_gmii.v
 * (CTRL)
 */
#define MP1_ETHERNET_CONTROL_STOP	0x000000b8U
#define MP1_ETHERNET_CONTROL_RUN	0x000000bbU

/*
 * The status register's bits the driver reads: the transmit and receive DMA
 * at work.
 *
 * Values referenced: Lumiere GPU aa6d37ee rtl/soc/mp1/eth/mp_eth_gmii.v
 * (status_word)
 */
#define MP1_ETHERNET_STATUS_BUSY	0x00000003U

/*
 * The interrupt bits, which are written back to be cleared.
 *
 * Values referenced: Lumiere GPU aa6d37ee rtl/soc/mp1/eth/mp_eth_gmii.v
 * (IRQ_STAT, IRQ_EN)
 */
#define MP1_ETHERNET_IRQ_TX_DONE	0x00000001U
#define MP1_ETHERNET_IRQ_RX_DONE	0x00000002U
#define MP1_ETHERNET_IRQ_DMA_ERROR	0x00000010U
#define MP1_ETHERNET_IRQ_ALL		0x0000001fU

/* The interrupts of a running interface. */
#define MP1_ETHERNET_IRQ_RUNNING	(MP1_ETHERNET_IRQ_TX_DONE | MP1_ETHERNET_IRQ_RX_DONE | \
					 MP1_ETHERNET_IRQ_DMA_ERROR)

/*
 * The descriptor's control word: the owner bit, the interrupt request and the
 * length.  The MAC writes back the length, with the owner bit clear; a
 * received length is in the low 12 bits.
 *
 * Values referenced: Lumiere GPU aa6d37ee rtl/soc/mp1/eth/mp_eth_dma.v
 * (the descriptor at its head, D_RX_WB_AW, D_TX_WB_AW)
 */
#define MP1_ETHERNET_DESCRIPTOR_OWN		0x80000000U
#define MP1_ETHERNET_DESCRIPTOR_INTERRUPT	0x40000000U
#define MP1_ETHERNET_DESCRIPTOR_RX_LENGTH	0x00000fffU

/*
 * The descriptor's status word.
 *
 * Values referenced: Lumiere GPU aa6d37ee rtl/soc/mp1/eth/mp_eth_dma.v
 * (TX status, RX status)
 */
#define MP1_ETHERNET_TX_STATUS_DONE	0x00000001U
#define MP1_ETHERNET_TX_STATUS_ERROR	0x00000002U
#define MP1_ETHERNET_RX_STATUS_OK	0x00000001U

/* What a read of an absent block gives when it does not fault. */
#define MP1_ETHERNET_ABSENT_ONES	0xffffffffU
#define MP1_ETHERNET_ABSENT_POISON	0xdeadbeefU

/*
 * The rings' geometry.  Both rings have 256 descriptors, so that the 8-bit
 * head and tail wrap with the ring wherever the heads stand.  The transmit
 * buffers are 64, which divides 256.  One receive descriptor is kept back.
 */
#define MP1_ETHERNET_RING_COUNT		256U
#define MP1_ETHERNET_INDEX_MASK		255U
#define MP1_ETHERNET_TX_BUFFERS		64U
#define MP1_ETHERNET_RX_ARMED		255U
#define MP1_ETHERNET_DESCRIPTOR_BYTES	16U
#define MP1_ETHERNET_RING_BYTES		(MP1_ETHERNET_RING_COUNT * MP1_ETHERNET_DESCRIPTOR_BYTES)
#define MP1_ETHERNET_BUFFER_BYTES	2048U

/*
 * The frames: the shortest and longest the driver sends (the header, a VLAN
 * tag and the MTU of 1500), the shortest it puts on the wire, and the shortest
 * and longest it takes, frame check sequence included.
 */
#define MP1_ETHERNET_HEADER_BYTES	14U
#define MP1_ETHERNET_MIN_FRAME		60U
#define MP1_ETHERNET_MAX_FRAME		1518U
#define MP1_ETHERNET_RX_MIN		64U
#define MP1_ETHERNET_RX_MAX		1522U
#define MP1_ETHERNET_FCS_BYTES		4U
#define MP1_ETHERNET_MTU		1500U

/* The memory the SoC's DMA reaches: DDR at 0x80000000, one GiB. */
#define MP1_ETHERNET_DDR_BASE		0x80000000ULL
#define MP1_ETHERNET_DDR_END		0xc0000000ULL

/*
 * The waits and the intervals: how long the DMA may take to stop and how often
 * it is looked at, the service thread's period, how long the transmitter may
 * make no progress, the window the restarts are counted in and the count that
 * gives the interface up, and the shortest time between two reports of damaged
 * frames.
 */
#define MP1_ETHERNET_QUIESCE_MS		20U
#define MP1_ETHERNET_QUIESCE_SLEEP_US	100U
#define MP1_ETHERNET_SERVICE_MS		20U
#define MP1_ETHERNET_STALL_MS		2000U
#define MP1_ETHERNET_RESTART_WINDOW_MS	60000U
#define MP1_ETHERNET_RESTART_LIMIT	4U
#define MP1_ETHERNET_DAMAGE_LOG_MS	60000U

/* The reflected polynomial of the Ethernet frame check sequence (IEEE 802.3). */
#define MP1_ETHERNET_CRC_POLYNOMIAL	0xedb88320U

/* The interface's name. */
#define MP1_ETHERNET_NAME		"en0"

/* Marks a parameter that the interrupt layer passes but the handler does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/* What one look at the receive ring found. */
enum mp1_ethernet_receive {
	/* The ring holds no received frame, or the interface is closed. */
	MP1_ETHERNET_RECEIVE_EMPTY,

	/* A descriptor was taken off the ring, and its frame was thrown away. */
	MP1_ETHERNET_RECEIVE_DROPPED,

	/* A frame was copied into a packet; its check sequence is still to be checked. */
	MP1_ETHERNET_RECEIVE_FRAME
};

/*
 * One descriptor as the MAC reads and writes it.
 *
 * The CPU writes the address and the status and then hands the descriptor
 * over by writing control with the owner bit; the MAC hands it back by
 * writing control with the bit clear and the status.
 */
struct mp1_ethernet_descriptor {
	volatile uint32_t address_low;
	volatile uint32_t address_high;
	volatile uint32_t control;
	volatile uint32_t status;
};

/*
 * The attached MAC.
 *
 * There is one, filled by the attach and kept for the life of the system.
 * The lock serializes the rings, the indices, the state flags and the
 * register writes; the interrupt takes it too.  The transition mutex orders
 * open, close and restart, and is taken before the lock.  The receive side's
 * counters are touched by the network worker alone.
 */
struct mp1_ethernet {
	volatile uint8_t *registers;
	size_t registers_size;
	unsigned irq;
	struct spinlock lock;
	struct mutex transition;
	struct drv_dma_device *dma;
	struct drv_dma_buffer tx_ring;
	struct drv_dma_buffer rx_ring;
	struct drv_dma_buffer tx_buffers;
	struct drv_dma_buffer rx_buffers;

	/* Free running: the descriptor is the value modulo 256, the transmit buffer modulo 64. */
	uint32_t tx_producer;
	uint32_t tx_consumer;

	/* Free running: the receive descriptor and buffer are the value modulo 256. */
	uint32_t rx_consumer;

	/*
	 * opened lets the producers and the poll touch the rings; dead says
	 * the DMA did not stop, after which neither the rings nor the buffers
	 * are touched again; needs_restart asks the service thread to restart
	 * the MAC, for the reason restart_reason names; restarting says it is
	 * doing so, and the closed gate is only for the moment.
	 */
	bool opened;
	bool dead;
	bool needs_restart;
	bool restarting;
	const char *restart_reason;

	/* When the transmitter last made progress, in ticks. */
	uint64_t tx_progress_tick;

	/* The restarts within the window that starts at restart_window_tick. */
	unsigned restart_count;
	uint64_t restart_window_tick;

	/* Received frames thrown away, by why, and the interrupts that found nothing to do. */
	uint64_t bad_fcs;
	uint64_t bad_length;
	uint64_t bad_status;
	uint64_t empty_interrupts;

	/* When damaged frames were last reported; damage_reported says they were. */
	uint64_t damage_log_tick;
	bool damage_reported;

	bool irq_registered;
	uint8_t mac[6];
	struct net_device *net;
	struct thread *service_thread;
};

/* The one MAC; its registers are NULL until the attach maps them. */
static struct mp1_ethernet mp1_ethernet_state;

/* Nonzero once an attach was tried; set by the boot thread alone. */
static int mp1_ethernet_tried;

/*
 * The tables of the frame check sequence, four bytes at a time.  Filled by
 * the attach before the interface exists, then only read.
 */
static uint32_t mp1_ethernet_crc_table[4][256];

static int mp1_ethernet_open(struct net_device *net);
static void mp1_ethernet_close(struct net_device *net);
static int mp1_ethernet_transmit(struct net_device *net, struct packet_buf *packet);
static unsigned mp1_ethernet_poll(struct net_device *net, unsigned budget);

/* The network callbacks; the buffers stay with the MAC across closes. */
static const struct net_device_ops mp1_ethernet_operations = {
	mp1_ethernet_open,
	mp1_ethernet_close,
	mp1_ethernet_transmit,
	mp1_ethernet_poll,
	NULL,
	NULL,
	NULL
};

static uint32_t read_register(const struct mp1_ethernet *device, uint32_t offset);
static void write_register(struct mp1_ethernet *device, uint32_t offset, uint32_t value);
static void build_crc_table(void);
static uint32_t frame_crc(const uint8_t *data, size_t length);
static int allocate_memory(struct mp1_ethernet *device, int coherent);
static int check_reach(const struct drv_dma_buffer *buffer);
static void release_unpublished(struct mp1_ethernet *device);
static int choose_mac(struct mp1_ethernet *device, const struct drv_fdt *fdt, uint32_t node);
static int publish_interface(struct mp1_ethernet *device);
static int create_service(struct mp1_ethernet *device);
static void abort_service(struct mp1_ethernet *device);
static void start_service(struct mp1_ethernet *device);
static int wait_idle(const struct mp1_ethernet *device, uint32_t *status);
static void log_statistics(struct mp1_ethernet *device);
static int quiesce(struct mp1_ethernet *device);
static int prepare_rings(struct mp1_ethernet *device);
static void arm_receive(struct mp1_ethernet *device, unsigned index);
static void start_running(struct mp1_ethernet *device);
static void restart(struct mp1_ethernet *device);
static unsigned reclaim_transmitted(struct mp1_ethernet *device);
static void report_tx_errors(struct net_device *net, unsigned errors);
static enum mp1_ethernet_receive receive_one(struct mp1_ethernet *device, struct packet_buf **packet, uint32_t *check_sequence);
static void report_damage(struct mp1_ethernet *device);
static void mp1_ethernet_interrupt(int irq, kern_irq_ack_t acknowledge, void *argument);
static void service_once(struct mp1_ethernet *device);
static void service_worker(void *argument);

/*
 * Takes the MAC the device tree describes and publishes it as en0.
 */
int
drv_mp1_ethernet_attach(
	const struct drv_fdt *fdt,
	int dma_default_coherent)
{
	struct mp1_ethernet *device;
	const uint8_t *value;
	const char *stage;
	uint64_t address;
	uint64_t size;
	uint32_t node;
	uint32_t control;
	uint32_t status;
	uint32_t length;
	void *mapped;
	bool enabled;
	int coherent;
	int error;

	/* Refuses a missing tree. */
	if (fdt == NULL)
		return EINVAL;

	/* The SoC has one MAC, which is brought up once. */
	if (mp1_ethernet_tried)
		return EALREADY;

	/* The attempt is the only one, whatever comes of it. */
	mp1_ethernet_tried = 1;

	/* Finds the MAC; a tree without it, or with it switched off, has none. */
	error = drv_fdt_find_compatible(fdt, "lumiere,mp1-gmac", DRV_FDT_NO_NODE, &node);
	if (error != 0)
		return ENOENT;

	/* A node switched off names no MAC either. */
	enabled = drv_fdt_node_enabled(fdt, node);
	if (!enabled)
		return ENOENT;

	/* Takes the one slot, and readies its locks. */
	device = &mp1_ethernet_state;
	kern_memset(device, 0, sizeof(*device));
	spin_init(&device->lock, LOCK_RANK_DEVICE, "mp1-ethernet");
	stage = "lock";
	error = mutex_init(&device->transition, LOCK_RANK_DEVICE, "mp1-ethernet state");
	if (error != 0)
		goto fail;

	/* Finds the MAC's registers, which must cover all that are used. */
	stage = "registers";
	error = drv_fdt_reg(fdt, node, 0, &address, &size);
	if (error != 0 || size < MP1_ETHERNET_REGISTERS_END) {
		error = ENXIO;
		goto fail;
	}

	/* Finds the interrupt's number at the interrupt controller. */
	stage = "interrupt number";
	error = drv_fdt_property(fdt, node, "interrupts", &value, &length);
	if (error != 0 || length < 4U) {
		error = ENXIO;
		goto fail;
	}

	/* Takes the number from the property's first cell. */
	device->irq = (unsigned)drv_fdt_cells_value(value, 0, 1U);

	/* Maps the registers as device memory. */
	stage = "mapping";
	error = kern_device_map(address, (size_t)size, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0)
		goto fail;

	/* Keeps the mapping for every later access. */
	device->registers = mapped;
	device->registers_size = (size_t)size;

	/* A control register that gives no register's value means the node names no MAC. */
	stage = "presence";
	control = read_register(device, MP1_ETHERNET_CONTROL);
	if (control == MP1_ETHERNET_ABSENT_ONES || control == MP1_ETHERNET_ABSENT_POISON) {
		error = ENODEV;
		goto fail;
	}

	/* Stops whatever an earlier stage of the boot left running, and takes no interrupt. */
	write_register(device, MP1_ETHERNET_CONTROL, MP1_ETHERNET_CONTROL_STOP);
	write_register(device, MP1_ETHERNET_IRQ_ENABLE, 0);
	(void)read_register(device, MP1_ETHERNET_CONTROL);

	/* A DMA that does not stop may write anywhere: no memory is taken for it. */
	error = wait_idle(device, &status);
	if (error != 0) {
		kern_logf("mp1-ethernet: the DMA did not stop (status %08x); the interface is off\n", status);
		release_unpublished(device);
		return error;
	}

	/* Allocates the rings and buffers, uncached unless the DMA sees the caches. */
	stage = "DMA memory";
	coherent = drv_fdt_dma_coherent(fdt, node, dma_default_coherent);
	error = allocate_memory(device, coherent);
	if (error == ENOTSUP) {
		/* Without an uncached view the MAC would not see what the CPU writes. */
		kern_logf("mp1-ethernet: no uncached memory for the rings; the interface is off\n");
		release_unpublished(device);
		return ENOTSUP;
	}

	/* Gives back the memory of a failed allocation or an address the DMA cannot reach. */
	if (error != 0)
		goto fail;

	/* Picks the station address. */
	stage = "MAC address";
	error = choose_mac(device, fdt, node);
	if (error != 0)
		goto fail;

	/* Readies the tables that check the received frames. */
	build_crc_table();

	/* Holds the interrupt off at the PLIC until the interface opens. */
	stage = "interrupt";
	kern_irq_mask((int)device->irq);

	/* Asks for the level-triggered, active-high line the MAC drives. */
	error = kern_irq_set_mode((int)device->irq, KERN_IRQ_TRIGGER_LEVEL, KERN_IRQ_POLARITY_HIGH);
	if (error != 0)
		goto fail;

	/* Binds the handler, which a failed attach unbinds again. */
	error = kern_irq_register((int)device->irq, mp1_ethernet_interrupt, device);
	if (error != 0)
		goto fail;

	/* Records that the handler reaches the device. */
	device->irq_registered = true;

	/* Makes the thread that wakes the worker and restarts a stuck MAC, not yet running. */
	stage = "service thread";
	error = create_service(device);
	if (error != 0)
		goto fail;

	/* Publishes the network interface. */
	stage = "network interface";
	error = publish_interface(device);
	if (error != 0) {
		abort_service(device);
		goto fail;
	}

	/* Lets the service thread run now that there is an interface to serve. */
	start_service(device);

	/* Reports the MAC ready. */
	kern_logf("mp1-ethernet: %s ready, MAC %02x:%02x:%02x:%02x:%02x:%02x, irq %u%s\n",
		  MP1_ETHERNET_NAME,
		  device->mac[0],
		  device->mac[1],
		  device->mac[2],
		  device->mac[3],
		  device->mac[4],
		  device->mac[5],
		  device->irq,
		  coherent ? ", coherent" : ", uncached");

	/* Succeeded: networkd can open the interface. */
	return 0;

fail:
	/* Gives back what the attach took; the MAC never ran on its memory. */
	kern_logf("mp1-ethernet: failed at %s (%d)\n", stage, error);
	release_unpublished(device);

	/* Reports why the MAC is not attached. */
	return error;
}

/* Reads one register of the MAC. */
static uint32_t
read_register(
	const struct mp1_ethernet *device,
	uint32_t offset)
{
	uint32_t value;

	/* Reads it with device ordering. */
	value = kern_mmio_read32(device->registers + offset);

	/* Reports the register's contents. */
	return value;
}

/* Writes one register of the MAC. */
static void
write_register(
	struct mp1_ethernet *device,
	uint32_t offset,
	uint32_t value)
{
	/* Writes it with device ordering. */
	kern_mmio_write32(device->registers + offset, value);
}

/* Fills the tables of the frame check sequence. */
static void
build_crc_table(
	void)
{
	uint32_t value;
	unsigned byte;
	unsigned bit;
	unsigned table;

	/* The first table is the check sequence of each single byte, a bit at a time. */
	for (byte = 0; byte < 256U; byte++) {
		value = byte;
		for (bit = 0; bit < 8U; bit++) {
			if ((value & 1U) != 0) {
				value = MP1_ETHERNET_CRC_POLYNOMIAL ^ (value >> 1);
			} else {
				value >>= 1;
			}
		}

		/* Records the byte's check sequence. */
		mp1_ethernet_crc_table[0][byte] = value;
	}

	/* Each further table carries the one before it over one more byte of zeros. */
	for (table = 1; table < 4U; table++) {
		for (byte = 0; byte < 256U; byte++) {
			value = mp1_ethernet_crc_table[table - 1U][byte];
			mp1_ethernet_crc_table[table][byte] = (value >> 8) ^ mp1_ethernet_crc_table[0][value & 0xffU];
		}
	}
}

/* Computes the Ethernet frame check sequence of a frame, as it goes on the wire. */
static uint32_t
frame_crc(
	const uint8_t *data,
	size_t length)
{
	uint32_t crc;

	/* Takes four bytes at a time, low byte first. */
	crc = 0xffffffffU;
	while (length >= 4U) {
		crc ^= (uint32_t)data[0];
		crc ^= (uint32_t)data[1] << 8;
		crc ^= (uint32_t)data[2] << 16;
		crc ^= (uint32_t)data[3] << 24;
		crc = mp1_ethernet_crc_table[3][crc & 0xffU] ^
		      mp1_ethernet_crc_table[2][(crc >> 8) & 0xffU] ^
		      mp1_ethernet_crc_table[1][(crc >> 16) & 0xffU] ^
		      mp1_ethernet_crc_table[0][crc >> 24];
		data += 4;
		length -= 4U;
	}

	/* Takes the bytes left over one at a time. */
	while (length != 0) {
		crc = mp1_ethernet_crc_table[0][(crc ^ *data) & 0xffU] ^ (crc >> 8);
		data++;
		length--;
	}

	/* Reports the complement, which is what the sender appended. */
	return ~crc;
}

/*
 * Makes the DMA device and allocates the rings and buffers, and checks that
 * all of them are in memory the DMA reaches.
 */
static int
allocate_memory(
	struct mp1_ethernet *device,
	int coherent)
{
	struct drv_dma_constraints constraints;
	int error;

	/*
	 * Describes what the MAC's DMA reaches.  The segment limit bounds an
	 * allocation, so it is the receive buffers', the largest one; no single
	 * descriptor covers more than one buffer.
	 */
	kern_memset(&constraints, 0, sizeof(constraints));
	constraints.address_bits = 32U;
	constraints.max_segment_size = MP1_ETHERNET_RING_COUNT * MP1_ETHERNET_BUFFER_BYTES;
	constraints.coherent = coherent;
	error = drv_dma_device_create(&constraints, &device->dma);
	if (error != 0)
		return error;

	/* Allocates the transmit ring, one page. */
	error = drv_dma_alloc_coherent(device->dma, MP1_ETHERNET_RING_BYTES, MP1_ETHERNET_RING_BYTES, &device->tx_ring);
	if (error != 0)
		return error;

	/* Allocates the receive ring, one page. */
	error = drv_dma_alloc_coherent(device->dma, MP1_ETHERNET_RING_BYTES, MP1_ETHERNET_RING_BYTES, &device->rx_ring);
	if (error != 0)
		return error;

	/* Allocates the transmit buffers. */
	error = drv_dma_alloc_coherent(device->dma,
				       MP1_ETHERNET_TX_BUFFERS * MP1_ETHERNET_BUFFER_BYTES,
				       MP1_ETHERNET_BUFFER_BYTES,
				       &device->tx_buffers);
	if (error != 0)
		return error;

	/* Allocates the receive buffers. */
	error = drv_dma_alloc_coherent(device->dma,
				       MP1_ETHERNET_RING_COUNT * MP1_ETHERNET_BUFFER_BYTES,
				       MP1_ETHERNET_BUFFER_BYTES,
				       &device->rx_buffers);
	if (error != 0)
		return error;

	/* Checks that the DMA reaches the rings and the buffers. */
	error = check_reach(&device->tx_ring);
	if (error != 0)
		return error;

	/* Checks the receive ring likewise. */
	error = check_reach(&device->rx_ring);
	if (error != 0)
		return error;

	/* Checks the transmit buffers likewise. */
	error = check_reach(&device->tx_buffers);
	if (error != 0)
		return error;

	/* Checks the receive buffers likewise. */
	error = check_reach(&device->rx_buffers);
	if (error != 0)
		return error;

	/* Succeeded: the MAC can reach all of its memory. */
	return 0;
}

/* Refuses an allocation outside the DDR the SoC's DMA reaches. */
static int
check_reach(
	const struct drv_dma_buffer *buffer)
{
	/* The MAC's bus answers an address outside DDR with an error. */
	if (buffer->device_address < MP1_ETHERNET_DDR_BASE ||
	    buffer->device_address >= MP1_ETHERNET_DDR_END ||
	    buffer->size > MP1_ETHERNET_DDR_END - buffer->device_address)
		return EFAULT;

	/* Succeeded: the whole allocation is in DDR. */
	return 0;
}

/* Gives back what an attach that failed took; the MAC never ran on the memory. */
static void
release_unpublished(
	struct mp1_ethernet *device)
{
	int error;

	/* Withdraws an interface slot that was taken but not published. */
	if (device->net != NULL) {
		net_device_destroy(device->net);
		device->net = NULL;
	}

	/* Unbinds the interrupt before anything it reaches goes away. */
	if (device->irq_registered) {
		error = kern_irq_unregister((int)device->irq, mp1_ethernet_interrupt, device);
		if (error != 0) {
			kern_logf("mp1-ethernet: interrupt release failed (%d); memory kept\n", error);
			return;
		}

		/* Records that no handler reaches the memory any more. */
		device->irq_registered = false;
	}

	/* Returns the receive buffers. */
	if (device->rx_buffers.address != NULL)
		drv_dma_free_coherent(device->dma, &device->rx_buffers);

	/* Returns the transmit buffers. */
	if (device->tx_buffers.address != NULL)
		drv_dma_free_coherent(device->dma, &device->tx_buffers);

	/* Returns the receive ring. */
	if (device->rx_ring.address != NULL)
		drv_dma_free_coherent(device->dma, &device->rx_ring);

	/* Returns the transmit ring. */
	if (device->tx_ring.address != NULL)
		drv_dma_free_coherent(device->dma, &device->tx_ring);

	/* Drops the DMA device once nothing is allocated from it. */
	if (device->dma != NULL) {
		error = drv_dma_device_destroy(device->dma);
		if (error != 0) {
			kern_logf("mp1-ethernet: DMA release failed (%d)\n", error);
			return;
		}
	}

	/* Drops the registers' mapping. */
	if (device->registers != NULL)
		(void)kern_device_unmap((void *)device->registers, device->registers_size);

	/* Leaves the slot empty. */
	kern_memset(device, 0, sizeof(*device));
}

/*
 * Picks the station address: the node's local-mac-address, or a random
 * locally administered one.  The MAC's own reset value is the same on every
 * board, so it is not used.
 */
static int
choose_mac(
	struct mp1_ethernet *device,
	const struct drv_fdt *fdt,
	uint32_t node)
{
	const uint8_t *value;
	uint32_t length;
	unsigned nonzero;
	unsigned index;
	int error;

	/* Uses the node's address when it is a six-byte unicast address that is not zero. */
	error = drv_fdt_property(fdt, node, "local-mac-address", &value, &length);
	if (error == 0 && length == sizeof(device->mac) && (value[0] & 1U) == 0) {
		nonzero = 0;
		for (index = 0; index < sizeof(device->mac); index++)
			nonzero |= value[index];

		/* A zero address names no station. */
		if (nonzero != 0) {
			kern_memcpy(device->mac, value, sizeof(device->mac));
			return 0;
		}
	}

	/* Makes up a random address. */
	error = kern_random_read(device->mac, sizeof(device->mac), 0);
	if (error != 0)
		return error;

	/* Marks it locally administered and unicast, so it cannot clash with a vendor's. */
	device->mac[0] = (uint8_t)((device->mac[0] & 0xfeU) | 0x02U);
	kern_logf("mp1-ethernet: no address in the tree, using a random one, which another board may have too\n");

	/* Succeeded: the made-up address. */
	return 0;
}

/* Publishes the MAC as the network interface en0. */
static int
publish_interface(
	struct mp1_ethernet *device)
{
	int error;

	/* Takes an interface slot. */
	device->net = net_device_alloc();
	if (device->net == NULL)
		return ENOMEM;

	/* Describes an Ethernet port that runs at 1000 Mbps with a fixed MTU. */
	kern_memcpy(device->net->name, MP1_ETHERNET_NAME, sizeof(MP1_ETHERNET_NAME));
	device->net->mtu = MP1_ETHERNET_MTU;
	device->net->mtu_max = MP1_ETHERNET_MTU;
	device->net->link_mbps = 1000U;
	device->net->hwaddr_len = 6U;
	kern_memcpy(device->net->hwaddr, device->mac, 6U);
	device->net->flags = NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	device->net->ops = &mp1_ethernet_operations;
	device->net->driver_data = device;

	/* Publishes it. */
	error = net_device_create(device->net);
	if (error != 0)
		return error;

	/* Succeeded: the interface exists. */
	return 0;
}

/*
 * Makes the thread that wakes the worker after a lost interrupt and restarts a
 * stuck MAC.  It does not run until start_service().
 */
static int
create_service(
	struct mp1_ethernet *device)
{
	int error;

	/* Creates the thread, without which a stuck MAC would stay stuck. */
	error = kthread_create(service_worker, device, SCHED_PRIORITY_DEFAULT, &device->service_thread);
	if (error != 0)
		return error;

	/* Succeeded: the thread waits to be started. */
	return 0;
}

/* Destroys the service thread of an attach that failed before starting it. */
static void
abort_service(
	struct mp1_ethernet *device)
{
	int error;

	/* A thread that never ran can always be destroyed. */
	error = thread_abort_new(device->service_thread);
	if (error != 0)
		kern_logf("mp1-ethernet: service thread release failed (%d)\n", error);

	/* Forgets the thread, which no longer exists. */
	device->service_thread = NULL;
}

/* Starts the service thread on the published interface. */
static void
start_service(
	struct mp1_ethernet *device)
{
	/* Keeps the interface for the thread, which lives as long as the system. */
	net_device_ref(device->net);

	/* Lets it run. */
	thread_start(device->service_thread);
}

/*
 * Waits, asleep between the looks, until both BUSY bits are clear.  The last
 * status read is returned in *status.
 *
 * Returns 0 with the DMA idle, or EBUSY when a look taken after the limit
 * passed still shows it busy.
 */
static int
wait_idle(
	const struct mp1_ethernet *device,
	uint32_t *status)
{
	uint64_t deadline;
	uint64_t now;

	/* Waits for the frame the DMA is moving to be done. */
	deadline = clock_ticks_ceil() + kern_ms_to_ticks(MP1_ETHERNET_QUIESCE_MS);
	for (;;) {
		/*
		 * Takes the time before the look, so that a thread kept off the
		 * CPU between the two is not given up on by a look taken before
		 * the limit.
		 */
		now = clock_ticks();

		/* The DMA is idle once both BUSY bits are clear. */
		*status = read_register(device, MP1_ETHERNET_STATUS);
		if ((*status & MP1_ETHERNET_STATUS_BUSY) == 0)
			return 0;

		/* A DMA still busy after the limit is given up on. */
		if (now >= deadline)
			break;

		/* Lets other threads run meanwhile. */
		kern_usleep_range(MP1_ETHERNET_QUIESCE_SLEEP_US, MP1_ETHERNET_QUIESCE_SLEEP_US);
	}

	/* The DMA is stuck. */
	return EBUSY;
}

/*
 * Writes one line of what the MAC and the driver counted since boot, for a
 * close or a restart.
 */
static void
log_statistics(
	struct mp1_ethernet *device)
{
	unsigned long irq;
	uint64_t bad_length;
	uint64_t bad_status;
	uint64_t empty_interrupts;
	uint32_t sent;
	uint32_t received;
	uint32_t crc_errors;
	uint32_t drops;

	/* Takes the MAC's counters and the driver's together. */
	irq = spin_lock_irqsave(&device->lock);

	sent = read_register(device, MP1_ETHERNET_TX_COUNT);
	received = read_register(device, MP1_ETHERNET_RX_COUNT);
	crc_errors = read_register(device, MP1_ETHERNET_RX_CRC_ERRORS);
	drops = read_register(device, MP1_ETHERNET_RX_DROPS);
	bad_length = device->bad_length;
	bad_status = device->bad_status;
	empty_interrupts = device->empty_interrupts;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Writes them outside the lock. */
	kern_logf("mp1-ethernet: %s: MAC sent %u, received %u, CRC errors %u, dropped %u; bad length %llu, bad status %llu, empty interrupts %llu\n",
		  MP1_ETHERNET_NAME,
		  sent,
		  received,
		  crc_errors,
		  drops,
		  (unsigned long long)bad_length,
		  (unsigned long long)bad_status,
		  (unsigned long long)empty_interrupts);
}

/*
 * Stops the MAC and waits until its DMA is idle, so that the rings and the
 * buffers are the CPU's.  The caller holds the transition mutex and has closed
 * the producers' gate (opened is false).
 *
 * A DMA that does not stop may still be writing: the interface is then given
 * up for the life of the system, and its memory is never touched again.
 */
static int
quiesce(
	struct mp1_ethernet *device)
{
	unsigned long irq;
	uint32_t status;
	int error;

	/*
	 * Holds the MAC's interrupts off and stops both directions.  The rings
	 * are about to be built again or left alone, so a restart asked for
	 * until now is met by this; none can be asked for again before a start.
	 */
	irq = spin_lock_irqsave(&device->lock);

	device->needs_restart = false;
	write_register(device, MP1_ETHERNET_IRQ_ENABLE, 0);
	write_register(device, MP1_ETHERNET_CONTROL, MP1_ETHERNET_CONTROL_STOP);
	(void)read_register(device, MP1_ETHERNET_CONTROL);

	spin_unlock_irqrestore(&device->lock, irq);

	/* The DMA is idle once both BUSY bits are clear. */
	error = wait_idle(device, &status);
	if (error == 0)
		return 0;

	/* Gives the interface up; its memory stays with the MAC. */
	irq = spin_lock_irqsave(&device->lock);

	device->dead = true;
	device->opened = false;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Withdraws the carrier and says why. */
	(void)net_device_set_carrier(device->net, 0);
	kern_logf("mp1-ethernet: %s: the DMA did not stop (status %08x); the interface is off\n",
		  MP1_ETHERNET_NAME,
		  status);

	/* Reports the MAC as unusable. */
	return EIO;
}

/*
 * Empties both rings and gives every receive descriptor but one to the MAC,
 * starting at the MAC's heads.  The caller holds the lock and the MAC is
 * quiet.
 *
 * Returns ENODEV for a head that is no index of the ring.
 */
static int
prepare_rings(
	struct mp1_ethernet *device)
{
	uint32_t tx_head;
	uint32_t rx_head;
	unsigned count;

	/* Reads where the MAC's heads stand; only a reset moves them back to 0. */
	tx_head = read_register(device, MP1_ETHERNET_TX_HEAD);
	rx_head = read_register(device, MP1_ETHERNET_RX_HEAD);
	if (tx_head > MP1_ETHERNET_INDEX_MASK || rx_head > MP1_ETHERNET_INDEX_MASK)
		return ENODEV;

	/* Takes every descriptor back to the CPU. */
	kern_memset(device->tx_ring.address, 0, MP1_ETHERNET_RING_BYTES);
	kern_memset(device->rx_ring.address, 0, MP1_ETHERNET_RING_BYTES);

	/* Starts both rings at the heads. */
	device->tx_producer = tx_head;
	device->tx_consumer = tx_head;
	device->rx_consumer = rx_head;

	/* Gives every receive descriptor but the one before the head to the MAC. */
	for (count = 0; count < MP1_ETHERNET_RX_ARMED; count++)
		arm_receive(device, (rx_head + count) & MP1_ETHERNET_INDEX_MASK);

	/* Orders the descriptors before the registers that show them to the MAC. */
	kern_io_write_barrier();

	/* Succeeded: the rings are ready to run. */
	return 0;
}

/*
 * Points one receive descriptor at its buffer and gives it to the MAC.  The
 * caller holds the lock.
 */
static void
arm_receive(
	struct mp1_ethernet *device,
	unsigned index)
{
	struct mp1_ethernet_descriptor *descriptor;
	uint64_t address;

	/* Points the descriptor at its own buffer and clears its status. */
	descriptor = (struct mp1_ethernet_descriptor *)device->rx_ring.address + index;
	address = device->rx_buffers.device_address + index * MP1_ETHERNET_BUFFER_BYTES;
	descriptor->address_low = (uint32_t)address;
	descriptor->address_high = (uint32_t)(address >> 32);
	descriptor->status = 0;

	/* Hands it over only after the address and status are written. */
	kern_io_write_barrier();
	descriptor->control = MP1_ETHERNET_DESCRIPTOR_OWN | MP1_ETHERNET_DESCRIPTOR_INTERRUPT | MP1_ETHERNET_BUFFER_BYTES;

	/* Orders the hand-over before the tail that may be written next. */
	kern_io_write_barrier();
}

/*
 * Describes the prepared rings to the MAC and starts it, with its interrupts
 * on.  The caller holds the lock.
 */
static void
start_running(
	struct mp1_ethernet *device)
{
	uint32_t high;
	uint32_t low;

	/* Describes the transmit ring, empty: its tail is its head. */
	write_register(device, MP1_ETHERNET_TX_BASE_LOW, (uint32_t)device->tx_ring.device_address);
	write_register(device, MP1_ETHERNET_TX_BASE_HIGH, (uint32_t)(device->tx_ring.device_address >> 32));
	write_register(device, MP1_ETHERNET_TX_LENGTH, MP1_ETHERNET_RING_COUNT);
	write_register(device, MP1_ETHERNET_TX_TAIL, device->tx_producer & MP1_ETHERNET_INDEX_MASK);

	/* Describes the receive ring, whose tail is the one descriptor kept back. */
	write_register(device, MP1_ETHERNET_RX_BASE_LOW, (uint32_t)device->rx_ring.device_address);
	write_register(device, MP1_ETHERNET_RX_BASE_HIGH, (uint32_t)(device->rx_ring.device_address >> 32));
	write_register(device, MP1_ETHERNET_RX_LENGTH, MP1_ETHERNET_RING_COUNT);
	write_register(device,
		       MP1_ETHERNET_RX_TAIL,
		       (device->rx_consumer + MP1_ETHERNET_RX_ARMED) & MP1_ETHERNET_INDEX_MASK);

	/*
	 * Writes the station address, the first byte on the wire in the high
	 * byte of MAC_HI, and takes every destination (bit 31): the MAC has no
	 * multicast table, and the network layer drops what is not ours.
	 */
	high = 0x80000000U;
	high |= (uint32_t)device->mac[0] << 8;
	high |= device->mac[1];
	low = (uint32_t)device->mac[2] << 24;
	low |= (uint32_t)device->mac[3] << 16;
	low |= (uint32_t)device->mac[4] << 8;
	low |= device->mac[5];
	write_register(device, MP1_ETHERNET_MAC_LOW, low);
	write_register(device, MP1_ETHERNET_MAC_HIGH, high);

	/* Forgets old events, starts both directions and lets the MAC interrupt. */
	write_register(device, MP1_ETHERNET_IRQ_STATUS, MP1_ETHERNET_IRQ_ALL);
	write_register(device, MP1_ETHERNET_CONTROL, MP1_ETHERNET_CONTROL_RUN);
	write_register(device, MP1_ETHERNET_IRQ_ENABLE, MP1_ETHERNET_IRQ_RUNNING);

	/* The transmitter has nothing to do, so it is not behind. */
	device->tx_progress_tick = clock_ticks();
}

/* Opens the interface: fresh rings from the MAC's heads and the MAC started. */
static int
mp1_ethernet_open(
	struct net_device *net)
{
	struct mp1_ethernet *device;
	unsigned long irq;
	bool opened;
	bool dead;
	int error;

	/* Keeps every other change of the interface's state out while this one runs. */
	device = net->driver_data;
	mutex_lock(&device->transition);

	/* Samples whether the interface is given up or open already. */
	irq = spin_lock_irqsave(&device->lock);

	dead = device->dead;
	opened = device->opened;

	spin_unlock_irqrestore(&device->lock, irq);

	/* A MAC whose DMA did not stop cannot be given its memory again. */
	if (dead) {
		mutex_unlock(&device->transition);
		return EIO;
	}

	/* A repeated open keeps the running rings. */
	if (opened) {
		mutex_unlock(&device->transition);
		return 0;
	}

	/* Makes the MAC quiet before the rings are rebuilt. */
	error = quiesce(device);
	if (error == 0) {
		irq = spin_lock_irqsave(&device->lock);

		/* Builds the rings from the heads, then starts the MAC and opens the gate. */
		error = prepare_rings(device);
		if (error == 0) {
			start_running(device);
			device->opened = true;
			device->needs_restart = false;
		}

		spin_unlock_irqrestore(&device->lock, irq);
	}

	/* A MAC that would not stop or gives no head is not opened. */
	if (error != 0) {
		kern_logf("mp1-ethernet: %s: open failed (%d)\n", MP1_ETHERNET_NAME, error);
		mutex_unlock(&device->transition);
		return error;
	}

	/* Lets the PLIC deliver the interrupt and announces the fixed link. */
	kern_irq_unmask((int)device->irq);
	(void)net_device_set_carrier(net, 1);
	kern_logf("mp1-ethernet: %s: fixed 1000 Mbps link (the PHY's management bus is not wired)\n",
		  MP1_ETHERNET_NAME);

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);

	/* Succeeded: frames move by interrupt and the service thread. */
	return 0;
}

/*
 * Closes the interface: no more interrupts and the MAC stopped.  The buffers
 * stay; the frames not yet sent were copied, so nothing is given back.
 */
static void
mp1_ethernet_close(
	struct net_device *net)
{
	struct mp1_ethernet *device;
	unsigned long irq;
	bool dead;

	/* Keeps every other change of the interface's state out while this one runs. */
	device = net->driver_data;
	mutex_lock(&device->transition);

	/* Closes the producers' gate; a restart asked for is dropped. */
	irq = spin_lock_irqsave(&device->lock);

	device->opened = false;
	device->needs_restart = false;
	dead = device->dead;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Withdraws the carrier and holds the interrupt at the PLIC. */
	(void)net_device_set_carrier(net, 0);
	kern_irq_mask((int)device->irq);

	/* Stops the MAC; a DMA that does not stop is logged there. */
	if (!dead)
		(void)quiesce(device);

	/* Leaves what was counted in the log. */
	log_statistics(device);

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);
}

/* Copies one frame into the next free transmit buffer and hands it to the MAC. */
static int
mp1_ethernet_transmit(
	struct net_device *net,
	struct packet_buf *packet)
{
	struct mp1_ethernet *device;
	struct mp1_ethernet_descriptor *descriptor;
	uint64_t address;
	uint8_t *buffer;
	unsigned long irq;
	unsigned errors;
	unsigned index;
	unsigned slot;
	size_t length;
	int error;

	/* Refuses a missing packet. */
	if (packet == NULL)
		return EINVAL;

	/* Drops a frame too short for a header or too long for the interface. */
	device = net->driver_data;
	length = packet->length;
	if (length < MP1_ETHERNET_HEADER_BYTES || length > MP1_ETHERNET_MAX_FRAME) {
		packet_buf_free(packet);
		return EMSGSIZE;
	}

	/* Takes a free transmit buffer, if the interface runs. */
	error = 0;
	errors = 0;
	irq = spin_lock_irqsave(&device->lock);

	/* Decides whether the ring takes the frame, and why not. */
	if (!device->opened && device->restarting) {
		/* A restart closes the ring only for a moment: the frame is dropped, not the interface down. */
		error = ENOBUFS;
	} else if (!device->opened) {
		error = ENETDOWN;
	} else if (device->tx_producer - device->tx_consumer >= MP1_ETHERNET_TX_BUFFERS) {
		/* Frees what the MAC finished before giving the ring up as full. */
		errors = reclaim_transmitted(device);
		if (device->tx_producer - device->tx_consumer >= MP1_ETHERNET_TX_BUFFERS)
			error = ENOBUFS;
	}

	/* Copies the frame and hands its descriptor to the MAC. */
	if (error == 0) {
		slot = device->tx_producer % MP1_ETHERNET_TX_BUFFERS;
		index = device->tx_producer & MP1_ETHERNET_INDEX_MASK;
		buffer = (uint8_t *)device->tx_buffers.address + slot * MP1_ETHERNET_BUFFER_BYTES;
		kern_memcpy(buffer, packet->data, length);

		/* Pads a short frame, so that no old bytes go out. */
		if (length < MP1_ETHERNET_MIN_FRAME) {
			kern_memset(buffer + length, 0, MP1_ETHERNET_MIN_FRAME - length);
			length = MP1_ETHERNET_MIN_FRAME;
		}

		/* Points the descriptor at the copy and clears its status. */
		descriptor = (struct mp1_ethernet_descriptor *)device->tx_ring.address + index;
		address = device->tx_buffers.device_address + slot * MP1_ETHERNET_BUFFER_BYTES;
		descriptor->address_low = (uint32_t)address;
		descriptor->address_high = (uint32_t)(address >> 32);
		descriptor->status = 0;

		/* Hands it over only after the frame, the address and the status are written. */
		kern_io_write_barrier();
		descriptor->control = MP1_ETHERNET_DESCRIPTOR_OWN | MP1_ETHERNET_DESCRIPTOR_INTERRUPT | (uint32_t)length;

		/* An empty ring starts the clock the stall is measured from. */
		if (device->tx_producer == device->tx_consumer)
			device->tx_progress_tick = clock_ticks();

		/* Moves the tail past the descriptor only after it is handed over. */
		kern_io_write_barrier();
		device->tx_producer++;
		write_register(device, MP1_ETHERNET_TX_TAIL, device->tx_producer & MP1_ETHERNET_INDEX_MASK);
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* The frame was copied or refused: the packet goes back, and failures are counted. */
	packet_buf_free(packet);
	report_tx_errors(net, errors);

	/* Reports a closed interface or a full ring. */
	if (error != 0)
		return error;

	/* Succeeded: the frame is on the ring. */
	return 0;
}

/*
 * Takes back the sent transmit descriptors, receives up to the budget's
 * frames, and lets the MAC interrupt again once the ring is drained.
 */
static unsigned
mp1_ethernet_poll(
	struct net_device *net,
	unsigned budget)
{
	struct mp1_ethernet *device;
	struct packet_buf *packet;
	enum mp1_ethernet_receive outcome;
	unsigned long irq;
	unsigned errors;
	unsigned count;
	uint32_t check_sequence;
	uint32_t computed;

	/* Takes back what the MAC has sent. */
	device = net->driver_data;
	errors = 0;
	irq = spin_lock_irqsave(&device->lock);

	/* A closed ring is left as it is. */
	if (device->opened)
		errors = reclaim_transmitted(device);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Counts sent frames that failed. */
	report_tx_errors(net, errors);

	/* Takes at most the budget's frames off the ring, the dropped ones counted too. */
	for (count = 0; count < budget; count++) {
		packet = NULL;
		check_sequence = 0;
		outcome = receive_one(device, &packet, &check_sequence);
		if (outcome == MP1_ETHERNET_RECEIVE_EMPTY)
			break;

		/* Frees a packet that was allocated but holds no frame. */
		if (outcome == MP1_ETHERNET_RECEIVE_DROPPED) {
			/* Gives back the packet that was not filled. */
			if (packet != NULL)
				packet_buf_free(packet);

			/* The dropped frame counts against the budget all the same. */
			continue;
		}

		/*
		 * Checks the copy, not the uncached buffer, and outside the lock:
		 * the computation is long, and a damaged frame is dropped.
		 */
		computed = frame_crc(packet->data, packet->length);
		if (computed != check_sequence) {
			net->rx_errors++;
			net->rx_dropped++;
			packet_buf_free(packet);
			report_damage(device);
		} else {
			net_device_receive(net, packet);
		}
	}

	/* A drained ring lets the MAC interrupt again; a closed or stuck one stays quiet. */
	if (count < budget) {
		irq = spin_lock_irqsave(&device->lock);

		/* Only a running interface that needs no restart takes interrupts again. */
		if (device->opened && !device->needs_restart)
			write_register(device, MP1_ETHERNET_IRQ_ENABLE, MP1_ETHERNET_IRQ_RUNNING);

		spin_unlock_irqrestore(&device->lock, irq);
	}

	/* Reports the frames taken off the ring. */
	return count;
}

/*
 * Moves the transmit consumer up to the MAC's head.  The caller holds the
 * lock and the interface is open.
 *
 * Returns how many of the frames failed; a head past the frames on the ring
 * asks for a restart.
 */
static unsigned
reclaim_transmitted(
	struct mp1_ethernet *device)
{
	struct mp1_ethernet_descriptor *descriptor;
	uint32_t head;
	uint32_t advance;
	uint32_t status;
	unsigned errors;

	/* Reads how far the MAC has written back. */
	head = read_register(device, MP1_ETHERNET_TX_HEAD);
	advance = (head - device->tx_consumer) & MP1_ETHERNET_INDEX_MASK;

	/* A head that is no index, or past the frames on the ring, cannot be trusted. */
	if (head > MP1_ETHERNET_INDEX_MASK || advance > device->tx_producer - device->tx_consumer) {
		device->needs_restart = true;
		device->restart_reason = "the transmit head is out of range";
		return 0;
	}

	/* Reads the status only after the head that released it. */
	kern_io_read_barrier();

	/* A frame sent is progress. */
	if (advance != 0)
		device->tx_progress_tick = clock_ticks();

	/* Takes back each finished descriptor, counting the frames that failed. */
	errors = 0;
	while (advance != 0) {
		descriptor = (struct mp1_ethernet_descriptor *)device->tx_ring.address + (device->tx_consumer & MP1_ETHERNET_INDEX_MASK);
		status = descriptor->status;
		if ((status & MP1_ETHERNET_TX_STATUS_DONE) == 0 || (status & MP1_ETHERNET_TX_STATUS_ERROR) != 0)
			errors++;

		/* The descriptor and its buffer are the CPU's again. */
		device->tx_consumer++;
		advance--;
	}

	/* Reports the failed frames. */
	return errors;
}

/* Counts accepted frames that failed to be sent. */
static void
report_tx_errors(
	struct net_device *net,
	unsigned errors)
{
	/* Records each failure once. */
	while (errors != 0) {
		net_device_tx_error(net);
		errors--;
	}
}

/*
 * Copies the oldest received frame into a packet and gives a descriptor back
 * to the MAC.  Takes the lock.
 *
 * The frame check sequence the MAC stored after the frame is returned for the
 * caller to check.  A packet that was allocated but not filled is returned too,
 * for the caller to free.
 */
static enum mp1_ethernet_receive
receive_one(
	struct mp1_ethernet *device,
	struct packet_buf **packet,
	uint32_t *check_sequence)
{
	struct mp1_ethernet_descriptor *descriptor;
	enum mp1_ethernet_receive outcome;
	const uint8_t *buffer;
	uint8_t *payload;
	unsigned long irq;
	uint32_t head;
	uint32_t control;
	uint32_t status;
	uint32_t index;
	uint32_t reserve;
	uint32_t length;
	int good;
	int alloc_error;

	/* Holds the rings still while one frame is taken off. */
	irq = spin_lock_irqsave(&device->lock);

	/* A closed ring has nothing to give. */
	if (!device->opened) {
		spin_unlock_irqrestore(&device->lock, irq);
		return MP1_ETHERNET_RECEIVE_EMPTY;
	}

	/* A head that is no index of the ring cannot be trusted. */
	head = read_register(device, MP1_ETHERNET_RX_HEAD);
	if (head > MP1_ETHERNET_INDEX_MASK) {
		device->needs_restart = true;
		device->restart_reason = "the receive head is out of range";

		spin_unlock_irqrestore(&device->lock, irq);
		return MP1_ETHERNET_RECEIVE_EMPTY;
	}

	/* The MAC has written back no further frame. */
	index = device->rx_consumer & MP1_ETHERNET_INDEX_MASK;
	if (head == index) {
		spin_unlock_irqrestore(&device->lock, irq);
		return MP1_ETHERNET_RECEIVE_EMPTY;
	}

	/* Reads the descriptor only after the head that released it, then the frame. */
	kern_io_read_barrier();
	descriptor = (struct mp1_ethernet_descriptor *)device->rx_ring.address + index;
	control = descriptor->control;
	status = descriptor->status;
	length = control & MP1_ETHERNET_DESCRIPTOR_RX_LENGTH;
	kern_io_read_barrier();

	/* Takes a good frame of an ordinary length; counts anything else. */
	good = 0;
	if ((status & MP1_ETHERNET_RX_STATUS_OK) == 0) {
		device->bad_status++;
	} else if (length < MP1_ETHERNET_RX_MIN || length > MP1_ETHERNET_RX_MAX) {
		device->bad_length++;
	} else {
		good = 1;
	}

	/* Copies the frame without its check sequence into a packet, and the sequence aside. */
	outcome = MP1_ETHERNET_RECEIVE_DROPPED;
	if (good) {
		buffer = (const uint8_t *)device->rx_buffers.address + index * MP1_ETHERNET_BUFFER_BYTES;
		payload = NULL;
		*packet = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM,
					       length - MP1_ETHERNET_FCS_BYTES,
					       PACKET_BUF_ALLOC_RECEIVE,
					       &alloc_error);

		/* Takes room for the frame in the packet, if there is one. */
		if (*packet != NULL)
			payload = packet_buf_append(*packet, length - MP1_ETHERNET_FCS_BYTES);

		/* Copies the frame out of the uncached buffer. */
		if (payload != NULL) {
			kern_memcpy(payload, buffer, length - MP1_ETHERNET_FCS_BYTES);
			*check_sequence = (uint32_t)buffer[length - 4U];
			*check_sequence |= (uint32_t)buffer[length - 3U] << 8;
			*check_sequence |= (uint32_t)buffer[length - 2U] << 16;
			*check_sequence |= (uint32_t)buffer[length - 1U] << 24;
			outcome = MP1_ETHERNET_RECEIVE_FRAME;
		}
	} else {
		/* A frame the MAC or its length condemns is an error. */
		device->net->rx_errors++;
	}

	/* A frame not passed on is dropped, for want of a packet or for an error. */
	if (outcome != MP1_ETHERNET_RECEIVE_FRAME)
		device->net->rx_dropped++;

	/*
	 * Gives back the descriptor kept in reserve and keeps this one instead,
	 * then moves the tail past the one given back.
	 */
	reserve = (device->rx_consumer + MP1_ETHERNET_RX_ARMED) & MP1_ETHERNET_INDEX_MASK;
	arm_receive(device, reserve);
	device->rx_consumer++;
	write_register(device,
		       MP1_ETHERNET_RX_TAIL,
		       (device->rx_consumer + MP1_ETHERNET_RX_ARMED) & MP1_ETHERNET_INDEX_MASK);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Succeeded: a descriptor was taken off the ring. */
	return outcome;
}

/* Counts a frame damaged on its way to memory, and says so at most once a minute. */
static void
report_damage(
	struct mp1_ethernet *device)
{
	uint64_t now;
	uint64_t interval;

	/* Counts the frame. */
	device->bad_fcs++;

	/* Stays quiet for a while after a report. */
	now = clock_ticks();
	interval = kern_ms_to_ticks(MP1_ETHERNET_DAMAGE_LOG_MS);
	if (device->damage_reported && now - device->damage_log_tick < interval)
		return;

	/* Reports the count so far. */
	device->damage_reported = true;
	device->damage_log_tick = now;
	kern_logf("mp1-ethernet: %s: %llu received frames were damaged in the MAC and dropped\n",
		  MP1_ETHERNET_NAME,
		  (unsigned long long)device->bad_fcs);
}

/*
 * Clears the MAC's status, holds the frame interrupts off and wakes the
 * network worker.
 */
static void
mp1_ethernet_interrupt(
	int irq,
	kern_irq_ack_t acknowledge,
	void *argument)
{
	struct mp1_ethernet *device;
	unsigned long enabled;
	uint32_t status;
	uint32_t pending;
	uint32_t allowed;

	UNUSED_PARAMETER(irq);

	/* Reads what the MAC raised among what it was allowed to raise. */
	device = argument;
	enabled = spin_lock_irqsave(&device->lock);

	status = read_register(device, MP1_ETHERNET_IRQ_STATUS);
	allowed = read_register(device, MP1_ETHERNET_IRQ_ENABLE);
	pending = status & allowed;

	/*
	 * The interrupt controller raises the line again before it sees it
	 * drop, so an interrupt with nothing pending is ordinary.
	 */
	if (pending == 0) {
		device->empty_interrupts++;

		spin_unlock_irqrestore(&device->lock, enabled);

		/* Completes the claim; there is nothing to wake for. */
		kern_irq_send_eoi(acknowledge);
		return;
	}

	/* Clears the events, and keeps only the DMA error's interrupt on until the ring is drained. */
	write_register(device, MP1_ETHERNET_IRQ_STATUS, status);
	allowed = MP1_ETHERNET_IRQ_DMA_ERROR;

	/* A DMA error leaves the rings untrustworthy, and may repeat: no interrupt until the restart. */
	if ((pending & MP1_ETHERNET_IRQ_DMA_ERROR) != 0) {
		device->needs_restart = true;
		device->restart_reason = "a DMA error";
		allowed = 0;
	}

	/* Writes what may still interrupt, which lowers the line. */
	write_register(device, MP1_ETHERNET_IRQ_ENABLE, allowed);

	spin_unlock_irqrestore(&device->lock, enabled);

	/* Completes the PLIC's claim before waking the lower-ranked network worker. */
	kern_irq_send_eoi(acknowledge);
	net_device_schedule_poll(device->net);
}

/*
 * Restarts a MAC that reported an error or stopped making progress: stopped,
 * the rings rebuilt from its heads and started again.  The frames on the
 * transmit ring are counted as send errors.  A fourth restart within a minute
 * gives the interface up.
 */
static void
restart(
	struct mp1_ethernet *device)
{
	unsigned long irq;
	uint64_t now;
	uint64_t window;
	unsigned count;
	const char *reason;
	int error;

	/* Keeps every other change of the interface's state out while this one runs. */
	mutex_lock(&device->transition);

	/* Looks again at what asked for the restart, which close may have dropped. */
	now = clock_ticks();
	window = kern_ms_to_ticks(MP1_ETHERNET_RESTART_WINDOW_MS);
	irq = spin_lock_irqsave(&device->lock);

	/* Nothing is left to restart when the interface closed or gave up meanwhile. */
	if (!device->opened || device->dead || !device->needs_restart) {
		spin_unlock_irqrestore(&device->lock, irq);
		mutex_unlock(&device->transition);
		return;
	}

	/* Counts the restart within a window that starts with the first one. */
	if (device->restart_count == 0 || now - device->restart_window_tick >= window) {
		device->restart_window_tick = now;
		device->restart_count = 0;
	}

	/* Takes the reason and closes the gate while the MAC is restarted. */
	device->restart_count++;
	count = device->restart_count;
	reason = device->restart_reason;
	device->needs_restart = false;
	device->opened = false;
	device->restarting = true;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Says why, and what was counted so far. */
	kern_logf("mp1-ethernet: %s: %s, restarting\n", MP1_ETHERNET_NAME, reason);
	log_statistics(device);

	/* Stops the MAC; a DMA that does not stop gives the interface up there. */
	error = quiesce(device);
	if (error != 0) {
		irq = spin_lock_irqsave(&device->lock);

		device->restarting = false;

		spin_unlock_irqrestore(&device->lock, irq);

		mutex_unlock(&device->transition);
		return;
	}

	/* Counts the accepted frames whose fate is unknown as failed; the ring is closed, so they hold still. */
	report_tx_errors(device->net, device->tx_producer - device->tx_consumer);

	/* A MAC that keeps failing is left stopped. */
	if (count >= MP1_ETHERNET_RESTART_LIMIT) {
		irq = spin_lock_irqsave(&device->lock);

		device->dead = true;
		device->restarting = false;

		spin_unlock_irqrestore(&device->lock, irq);

		/* Withdraws the carrier and the interrupt, and says so. */
		(void)net_device_set_carrier(device->net, 0);
		kern_irq_mask((int)device->irq);
		kern_logf("mp1-ethernet: %s: too many restarts; the interface is off\n", MP1_ETHERNET_NAME);
		mutex_unlock(&device->transition);
		return;
	}

	/* Builds the rings again from the heads and starts. */
	irq = spin_lock_irqsave(&device->lock);

	/* Opens the gate again only on rings that could be built. */
	error = prepare_rings(device);
	if (error == 0) {
		start_running(device);
		device->opened = true;
	}

	/* The restart is over, whatever came of it. */
	device->restarting = false;

	spin_unlock_irqrestore(&device->lock, irq);

	/* A MAC that gives no head stays closed until the interface is opened again. */
	if (error != 0) {
		(void)net_device_set_carrier(device->net, 0);
		kern_logf("mp1-ethernet: %s: restart failed (%d)\n", MP1_ETHERNET_NAME, error);
	}

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);
}

/*
 * One round of the service: the transmitter's progress is looked at, a restart
 * asked for is done, and otherwise the network worker is woken for anything a
 * lost interrupt left on the rings.
 */
static void
service_once(
	struct mp1_ethernet *device)
{
	unsigned long irq;
	uint64_t now;
	uint64_t stall;
	unsigned errors;
	bool opened;
	bool wanted;

	/* Takes back what was sent, and asks for a restart of a transmitter that does not move. */
	stall = kern_ms_to_ticks(MP1_ETHERNET_STALL_MS);
	errors = 0;
	irq = spin_lock_irqsave(&device->lock);

	/* Looks at the transmitter only while the interface runs. */
	opened = device->opened;
	if (opened) {
		/* Takes back the sent frames, which is progress. */
		errors = reclaim_transmitted(device);
		now = clock_ticks();

		/* Frames that stay unsent for too long mean a stuck transmitter. */
		if (!device->needs_restart &&
		    device->tx_producer != device->tx_consumer &&
		    now - device->tx_progress_tick >= stall) {
			device->needs_restart = true;
			device->restart_reason = "the transmitter stalled";
		}
	}

	/* Remembers whether a restart is asked for. */
	wanted = device->needs_restart;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Counts sent frames that failed. */
	report_tx_errors(device->net, errors);

	/* Restarts, or wakes the worker while the interface is open. */
	if (wanted) {
		restart(device);
	} else if (opened) {
		net_device_schedule_poll(device->net);
	}
}

/* Serves the interface every 20 ms for the life of the system. */
static void
service_worker(
	void *argument)
{
	struct mp1_ethernet *device;

	/* Serves and sleeps until the next round. */
	device = argument;
	for (;;) {
		service_once(device);
		kern_thread_sleep_until(clock_ticks() + kern_ms_to_ticks(MP1_ETHERNET_SERVICE_MS));
	}
}

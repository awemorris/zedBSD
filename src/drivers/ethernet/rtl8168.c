/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Realtek RTL8111/8168 family of PCI Express Gigabit Ethernet
 * controllers.
 *
 * The controller has one memory BAR of byte, word and longword registers.
 * Its version is read from the transmit configuration register and picks
 * the per-chip steps; a version the driver's table does not list is left
 * alone.  A transmit ring and a receive ring of 16-byte descriptors carry
 * the frames, and one interrupt vector reports them.
 *
 * At attach the controller is reset with its interrupts masked, the rings
 * are allocated, and the controller is published as a network interface
 * under the station address the chip holds.  The controller does not reach
 * memory and the interface has no carrier until the interface is opened:
 * opening brings the PHY up, hands the rings to the controller and turns
 * bus mastering on, and closing reverses that.
 */

#include <drivers/ethernet/rtl8168.h>

#include <drivers/generic/dma.h>
#include <drivers/pci/pci.h>
#include <kern/clock.h>
#include <kern/device-io.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/lock.h>
#include <kern/net/net-device.h>
#include <kern/net/packet-buf.h>
#include <uapi/errno.h>

#include <stdbool.h>
#include <stdint.h>

#include "rtl8168-format.h"

/*
 * The PCI identity of the controllers.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl8169_pci_tbl, the entry for device 0x8168); FreeBSD 15.0-RELEASE-p12
 * sys/dev/rl/if_rlreg.h (RT_VENDORID, RT_DEVICEID_8168).
 */
#define RTL8168_PCI_VENDOR_REALTEK	0x10ecU
#define RTL8168_PCI_DEVICE_8168		0x8168U

/*
 * The smallest memory BAR the driver takes for the registers: the
 * registers it uses end well below 256 bytes.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (R8169_REGS_SIZE).
 */
#define RTL8168_REGISTER_BAR_MINIMUM	0x100U

/*
 * The controller's registers: the station address, the command, the
 * interrupt mask and status, the transmit and receive configurations, the
 * miscellaneous register that holds the receive data gate, and the one
 * that reports the FIFOs' state.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_registers: MAC0, ChipCmd, IntrMask, IntrStatus, TxConfig,
 * RxConfig, MCU, MISC); FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_IDR0, RL_COMMAND, RL_IMR, RL_ISR, RL_TXCFG, RL_RXCFG, RL_MISC);
 * OpenBSD sys/dev/ic/rtl81x9reg.h 1.105 (the same names).
 */
#define RTL8168_REG_STATION		0x0000U
#define RTL8168_REG_COMMAND		0x0037U
#define RTL8168_REG_INTERRUPT_MASK	0x003cU
#define RTL8168_REG_INTERRUPT_STATUS	0x003eU
#define RTL8168_REG_TX_CONFIG		0x0040U
#define RTL8168_REG_RX_CONFIG		0x0044U
#define RTL8168_REG_MCU_COMMAND		0x00d3U
#define RTL8168_REG_MISC		0x00f0U

/*
 * The fields of those registers: the command's reset bit, the receive
 * configuration's frame-acceptance bits, the transmit queue's empty flag,
 * the FIFOs' empty flags, and the gate that cuts the receive data path.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (CmdReset; RX_CONFIG_ACCEPT_MASK; TXCFG_EMPTY; RX_EMPTY, TX_EMPTY,
 * RXTX_EMPTY; RXDV_GATED_EN); FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_CMD_RESET, RL_TXCFG_QUEUE_EMPTY) and sys/dev/re/if_re.c (re_stop,
 * the RL_MISC bit 0x00080000).
 */
#define RTL8168_COMMAND_RESET		0x10U
#define RTL8168_RX_CONFIG_ACCEPT_MASK	0x0000003fU
#define RTL8168_TX_CONFIG_QUEUE_EMPTY	0x00000800U
#define RTL8168_MCU_RX_FIFO_EMPTY	0x10U
#define RTL8168_MCU_TX_FIFO_EMPTY	0x20U
#define RTL8168_MISC_RX_GATE		0x00080000U

/*
 * The interrupt sources, as the 16-bit status register has them, and the
 * ones the driver unmasks while the interface is open.  Frames sent are
 * not among them: the transmit ring is reclaimed by the poll.  A system
 * error is recorded when the status shows it but is never unmasked, as
 * some parts raise it for no reason.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_register_content: SYSErr, LinkChg, TxErr, RxErr, RxOK; the
 * interrupt mask set up in rtl_init_one); OpenBSD sys/dev/ic/rtl81x9reg.h
 * 1.105 (RL_ISR_SYSTEM_ERR, RL_ISR_LINKCHG, RL_ISR_TX_ERR, RL_ISR_RX_ERR,
 * RL_ISR_RX_OK).
 */
#define RTL8168_INTERRUPT_RX_OK			0x0001U
#define RTL8168_INTERRUPT_RX_ERROR		0x0002U
#define RTL8168_INTERRUPT_TX_ERROR		0x0008U
#define RTL8168_INTERRUPT_LINK_CHANGE		0x0020U
#define RTL8168_INTERRUPT_SYSTEM_ERROR		0x8000U
#define RTL8168_INTERRUPTS_RUNNING		(RTL8168_INTERRUPT_RX_OK | RTL8168_INTERRUPT_RX_ERROR | \
						 RTL8168_INTERRUPT_TX_ERROR | \
						 RTL8168_INTERRUPT_LINK_CHANGE)

/*
 * The transmit configuration's version of each controller the driver
 * knows.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_chip_infos, the RTL8168h entry: 0x541 under the mask 0x7cf, shifted
 * to the register's bit 20).
 */
#define RTL8168_VERSION_8168H		0x54100000U

/*
 * The PCI Express capability's link control register and the power
 * management bits in it (PCI Express Base Specification, the Link Control
 * register: ASPM Control in bits 1:0, Enable Clock Power Management in
 * bit 8).
 */
#define RTL8168_PCI_CAPABILITY_EXPRESS	0x10U
#define RTL8168_PCI_EXPRESS_LINK_CONTROL	0x10U
#define RTL8168_PCI_LINK_ASPM_MASK	0x0003U
#define RTL8168_PCI_LINK_CLOCK_PM	0x0100U

/*
 * The rings: descriptors per ring, the bytes of a descriptor, of a receive
 * buffer and of a transmit bounce buffer, which hold a whole frame, and
 * the alignments.  The receive ring holds about 6 ms of full-size frames
 * at 1 Gbit/s, for the network worker's pauses.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (NUM_TX_DESC); FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_RING_ALIGN).
 */
#define RTL8168_TX_COUNT		256U
#define RTL8168_RX_COUNT		512U
#define RTL8168_DESCRIPTOR_BYTES	16U
#define RTL8168_BUFFER_BYTES		2048U
#define RTL8168_RING_ALIGNMENT		256U

/*
 * The DMA address width the controller drives: its descriptor rings and
 * the buffers its descriptors name take 64-bit addresses, written as a low
 * and a high half.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_init_one, dma_set_mask_and_coherent with DMA_BIT_MASK(64)).
 */
#define RTL8168_DMA_BITS		64U
#define RTL8168_BUFFER_ALIGNMENT	64U

/*
 * The bounded waits, as a number of polls and the delay between two.  The
 * MAC reset and the FIFO drain follow the other drivers' loops; the gate
 * needs a moment before the FIFOs are looked at.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_reset, rtl_loop_wait_low(..., 100, 100); rtl_enable_rxdvgate,
 * fsleep(2000); rtl_wait_txrx_fifo_empty, rtl_loop_wait_high(..., 100, 42)).
 */
#define RTL8168_RESET_POLLS		100U
#define RTL8168_RESET_POLL_US		100U
#define RTL8168_DRAIN_POLLS		42U
#define RTL8168_DRAIN_POLL_US		100U
#define RTL8168_GATE_SETTLE_US		2000U

/*
 * How often the removal of the interrupt handler is retried when the
 * interrupt dispatcher still holds it, and the pause between two tries.
 */
#define RTL8168_IRQ_RELEASE_TRIES	10U
#define RTL8168_IRQ_RELEASE_US		1000U

/* The interface's MTU and how many controllers the driver serves. */
#define RTL8168_DEFAULT_MTU		1500U
#define RTL8168_MAX_DEVICES		4U

/* Marks a parameter that an interface passes but the callee does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * One attached controller.
 *
 * The lock serializes every register write after the interface has been
 * opened and the interrupt takes it too.  While the interface is not open
 * the interrupts are masked and nothing else touches the controller, so the
 * set-up that waits on the register windows may write without the lock.
 * An attached controller is kept for the life of the system.
 */
struct rtl8168_device {
	struct spinlock lock;
	struct drv_pci_device *pci;
	struct drv_pci_enable_state enable_state;
	struct drv_pci_mapping mapping;
	struct drv_pci_irq irq;
	void *irq_cookie;
	/*
	 * What attach has taken so far, which a failed attach gives back in
	 * the reverse order.
	 */
	unsigned bar_index;
	unsigned bar_claimed;
	unsigned enable_saved;
	unsigned bar_mapped;
	unsigned irq_allocated;
	unsigned irq_established;
	unsigned descriptors_allocated;
	unsigned tx_buffers_allocated;
	unsigned rx_buffers_allocated;
	/*
	 * The rings, allocated at attach and kept: one coherent block of the
	 * transmit then the receive descriptors, the receive buffers by slot,
	 * and the transmit bounce buffers by slot for frames the controller
	 * cannot reach in place.
	 */
	struct drv_dma_device *dma;
	struct drv_dma_buffer descriptors;
	struct drv_dma_buffer tx_buffers;
	struct drv_dma_buffer rx_buffers;
	struct rtl8168_descriptor *tx_ring;
	struct rtl8168_descriptor *rx_ring;
	uint64_t tx_ring_address;
	uint64_t rx_ring_address;
	/*
	 * The packets the transmit descriptors point at in place, by slot (NULL
	 * for a frame copied into the slot's bounce buffer), and the ones the
	 * controller has finished, linked by next, which the caller frees once
	 * the lock is released.  Guarded by the lock.
	 */
	struct packet_buf *tx_packets[RTL8168_TX_COUNT];
	struct packet_buf *tx_done;
	/*
	 * Whether the interface is open.  Guarded by the lock.  A system error
	 * the interrupt saw is held for the poll to report.
	 */
	unsigned opened;
	unsigned system_error;
	volatile uint8_t *registers;
	const struct rtl8168_chip *chip;
	struct net_device *net;
	char name[NET_DEVICE_NAME_MAX];
	uint8_t mac[6];
};

/*
 * The versions the driver knows.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_chip_infos, the RTL8168h entry).
 */
static const struct rtl8168_chip rtl8168_chips[] = {
	{ RTL8168_VERSION_8168H, RTL8168_FAMILY_H, 1U, "RTL8168H" },
};

/* The PCI identities the driver binds. */
static const struct drv_pci_id rtl8168_pci_ids[] = {
	{
		.vendor = RTL8168_PCI_VENDOR_REALTEK,
		.device = RTL8168_PCI_DEVICE_8168,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
	},
};

static int rtl8168_attach(struct drv_pci_device *pci, const struct drv_pci_id *id);

/* The PCI driver of the family. */
static struct drv_pci_driver rtl8168_pci_driver = {
	.name = "rtl8168",
	.ids = rtl8168_pci_ids,
	.id_count = sizeof(rtl8168_pci_ids) / sizeof(rtl8168_pci_ids[0]),
	.attach = rtl8168_attach,
};

/*
 * The attached controllers.
 *
 * A slot whose pci is NULL is free.  Slots are taken by attach on the boot
 * thread and never given back once the interface is published.
 */
static struct rtl8168_device rtl8168_devices[RTL8168_MAX_DEVICES];

static int rtl8168_open(struct net_device *net);
static void rtl8168_close(struct net_device *net);
static int rtl8168_transmit(struct net_device *net, struct packet_buf *packet);
static unsigned rtl8168_poll(struct net_device *net, unsigned budget);

/* The network callbacks. */
static const struct net_device_ops rtl8168_operations = {
	rtl8168_open,
	rtl8168_close,
	rtl8168_transmit,
	rtl8168_poll,
	NULL,
	NULL,
	NULL
};

static uint8_t read8(const struct rtl8168_device *device, uint32_t offset);
static uint16_t read16(const struct rtl8168_device *device, uint32_t offset);
static uint32_t read32(const struct rtl8168_device *device, uint32_t offset);
static void write8(struct rtl8168_device *device, uint32_t offset, uint8_t value);
static void write16(struct rtl8168_device *device, uint32_t offset, uint16_t value);
static void write32(struct rtl8168_device *device, uint32_t offset, uint32_t value);
static void set32(struct rtl8168_device *device, uint32_t offset, uint32_t bits);
static void clear32(struct rtl8168_device *device, uint32_t offset, uint32_t bits);
static struct rtl8168_device *take_slot(void);
static void release_unpublished(struct rtl8168_device *device);
static int release_interrupt(struct rtl8168_device *device);
static int map_registers(struct rtl8168_device *device);
static int identify_chip(struct rtl8168_device *device);
static void disable_link_power_management(struct rtl8168_device *device);
static void mask_interrupts(struct rtl8168_device *device);
static int reset_controller(struct rtl8168_device *device);
static int stop_controller(struct rtl8168_device *device);
static int read_station_address(struct rtl8168_device *device);
static int allocate_rings(struct rtl8168_device *device);
static int setup_interrupt(struct rtl8168_device *device);
static int rtl8168_interrupt(void *argument);
static int publish_interface(struct rtl8168_device *device);
static struct packet_buf *take_tx_done_locked(struct rtl8168_device *device);
static void free_tx_done(struct packet_buf *list);

/*
 * Registers the driver for the RTL8111/8168 controllers.
 */
int
drv_pci_rtl8168_driver_register(
	void)
{
	int error;

	/* Offers the family's PCI identity to the bus. */
	error = drv_pci_driver_register(&rtl8168_pci_driver);
	if (error != 0)
		return error;

	/* Succeeded: the bus binds the controllers it finds. */
	return 0;
}

/*
 * Resets a controller and publishes it.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_attach).
 */
static int
rtl8168_attach(
	struct drv_pci_device *pci,
	const struct drv_pci_id *id)
{
	struct rtl8168_device *device;
	uint32_t version;
	int release_error;
	int error;

	UNUSED_PARAMETER(id);

	/* Takes a free slot for the controller. */
	device = take_slot();
	if (device == NULL)
		return ENOSPC;
	device->pci = pci;
	spin_init(&device->lock, LOCK_RANK_DEVICE, "rtl8168");

	/* Maps the registers and turns on memory decoding; the controller stays off the bus. */
	error = map_registers(device);
	if (error != 0) {
		kern_logf("rtl8168: registers unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Learns which member of the family this is; an unknown one is left alone. */
	error = identify_chip(device);
	if (error != 0) {
		version = read32(device, RTL8168_REG_TX_CONFIG) & RTL8168_VERSION_MASK;
		kern_logf("rtl8168: unknown version 0x%08x\n", version);
		release_unpublished(device);
		return error;
	}

	/* Keeps the link out of the power states the controller mishandles. */
	disable_link_power_management(device);

	/* Masks the controller's interrupts before anything can raise one. */
	mask_interrupts(device);

	/* Resets the MAC, which stops whatever the firmware left it doing. */
	error = reset_controller(device);
	if (error != 0) {
		kern_logf("rtl8168: %s did not leave reset (%d)\n", device->chip->name, error);
		release_unpublished(device);
		return error;
	}

	/* Masks the interrupts again, which the reset may have changed. */
	mask_interrupts(device);

	/* Keeps the controller from reaching memory until the interface opens. */
	error = drv_pci_device_set_bus_master(device->pci, false);
	if (error != 0) {
		kern_logf("rtl8168: bus mastering unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Takes the address the chip was given at manufacture. */
	error = read_station_address(device);
	if (error != 0) {
		kern_logf("rtl8168: %s has no valid station address\n", device->chip->name);
		release_unpublished(device);
		return error;
	}

	/* Allocates the rings, which the controller sees only once the interface opens. */
	error = allocate_rings(device);
	if (error != 0) {
		kern_logf("rtl8168: %s rings unavailable (%d)\n", device->chip->name, error);
		release_unpublished(device);
		return error;
	}

	/* Connects the controller's interrupt. */
	error = setup_interrupt(device);
	if (error != 0) {
		kern_logf("rtl8168: interrupt unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Publishes the interface. */
	error = publish_interface(device);
	if (error != 0) {
		kern_logf("rtl8168: interface unavailable (%d)\n", error);

		/* Gives the interrupt back; a handler still in flight keeps the whole controller. */
		release_error = release_interrupt(device);
		if (release_error != 0) {
			kern_logf("rtl8168: interrupt handler busy (%d)\n", release_error);
			return error;
		}

		/* Gives back everything else the attach took. */
		release_unpublished(device);
		return error;
	}

	/* Tells which part was found and under which address. */
	kern_logf("rtl8168: %s: %s rev %u, address %02x:%02x:%02x:%02x:%02x:%02x\n",
		  device->name,
		  device->chip->name,
		  device->chip->revision,
		  device->mac[0],
		  device->mac[1],
		  device->mac[2],
		  device->mac[3],
		  device->mac[4],
		  device->mac[5]);

	/* Keeps the controller with its PCI device. */
	(void)drv_pci_device_set_driver_data(pci, device);

	/* Succeeded: the controller is published. */
	return 0;
}

/* Reads one byte register. */
static uint8_t
read8(
	const struct rtl8168_device *device,
	uint32_t offset)
{
	uint8_t value;

	/* Reads it with device ordering. */
	value = kern_mmio_read8(device->registers + offset);

	/* Reports the register's contents. */
	return value;
}

/* Reads one word register. */
static uint16_t
read16(
	const struct rtl8168_device *device,
	uint32_t offset)
{
	uint16_t value;

	/* Reads it with device ordering. */
	value = kern_mmio_read16(device->registers + offset);

	/* Reports the register's contents. */
	return value;
}

/* Reads one longword register. */
static uint32_t
read32(
	const struct rtl8168_device *device,
	uint32_t offset)
{
	uint32_t value;

	/* Reads it with device ordering. */
	value = kern_mmio_read32(device->registers + offset);

	/* Reports the register's contents. */
	return value;
}

/* Writes one byte register. */
static void
write8(
	struct rtl8168_device *device,
	uint32_t offset,
	uint8_t value)
{
	/* Writes it after every earlier store. */
	kern_mmio_write8(device->registers + offset, value);
}

/* Writes one word register. */
static void
write16(
	struct rtl8168_device *device,
	uint32_t offset,
	uint16_t value)
{
	/* Writes it after every earlier store. */
	kern_mmio_write16(device->registers + offset, value);
}

/* Writes one longword register. */
static void
write32(
	struct rtl8168_device *device,
	uint32_t offset,
	uint32_t value)
{
	/* Writes it after every earlier store. */
	kern_mmio_write32(device->registers + offset, value);
}

/* Sets bits of one longword register. */
static void
set32(
	struct rtl8168_device *device,
	uint32_t offset,
	uint32_t bits)
{
	uint32_t value;

	/* Writes the register back with the bits. */
	value = read32(device, offset);
	write32(device, offset, value | bits);
}

/* Clears bits of one longword register. */
static void
clear32(
	struct rtl8168_device *device,
	uint32_t offset,
	uint32_t bits)
{
	uint32_t value;

	/* Writes the register back without the bits. */
	value = read32(device, offset);
	write32(device, offset, value & ~bits);
}

/* Finds a controller slot no attached controller holds. */
static struct rtl8168_device *
take_slot(
	void)
{
	unsigned index;

	/* Looks for a slot no controller holds. */
	for (index = 0; index < RTL8168_MAX_DEVICES; index++) {
		/* A slot without a PCI device is free. */
		if (rtl8168_devices[index].pci == NULL)
			return &rtl8168_devices[index];
	}

	/* Every slot is taken. */
	return NULL;
}

/* Gives back what a failed attach took, in the reverse order, and frees the slot. */
static void
release_unpublished(
	struct rtl8168_device *device)
{
	/* Frees the receive buffers, which the controller never saw. */
	if (device->rx_buffers_allocated) {
		drv_dma_free_coherent(device->dma, &device->rx_buffers);
		device->rx_buffers_allocated = 0U;
	}

	/* Frees the transmit bounce buffers. */
	if (device->tx_buffers_allocated) {
		drv_dma_free_coherent(device->dma, &device->tx_buffers);
		device->tx_buffers_allocated = 0U;
	}

	/* Frees the descriptors. */
	if (device->descriptors_allocated) {
		drv_dma_free_coherent(device->dma, &device->descriptors);
		device->descriptors_allocated = 0U;
	}

	/* Unmaps the registers. */
	if (device->bar_mapped) {
		drv_pci_device_unmap_bar(device->pci, &device->mapping);
		device->bar_mapped = 0U;
		device->registers = NULL;
	}

	/* Puts decoding and bus mastering back as the firmware left them. */
	if (device->enable_saved) {
		(void)drv_pci_device_restore_enable_state(device->pci, &device->enable_state);
		device->enable_saved = 0U;
	}

	/* Gives the BAR back to the bus. */
	if (device->bar_claimed) {
		drv_pci_device_release_bar(device->pci, device->bar_index);
		device->bar_claimed = 0U;
	}

	/* Frees the slot. */
	device->pci = NULL;
}

/*
 * Takes the interrupt handler off and gives its vector back.
 *
 * The dispatcher may still be running the handler, in which case it keeps
 * the registration and the removal is tried again after a short pause; a
 * handler that stays busy leaves the interrupt connected and is reported.
 */
static int
release_interrupt(
	struct rtl8168_device *device)
{
	unsigned attempt;
	int error;

	/* Nothing to give back when the interrupt was never connected. */
	if (!device->irq_established && !device->irq_allocated)
		return 0;

	/* Takes the handler off, retrying while the dispatcher still holds it. */
	error = 0;
	if (device->irq_established) {
		for (attempt = 0; attempt < RTL8168_IRQ_RELEASE_TRIES; attempt++) {
			error = drv_pci_device_disestablish_irq_checked(device->pci, device->irq_cookie);
			if (error == 0)
				break;

			/* Gives the dispatcher time to finish with the handler. */
			kern_usleep_range(RTL8168_IRQ_RELEASE_US, RTL8168_IRQ_RELEASE_US);
		}

		/* A handler that stays registered keeps the vector too. */
		if (error != 0)
			return error;
		device->irq_established = 0U;
		device->irq_cookie = NULL;
	}

	/* Gives the vector back. */
	if (device->irq_allocated) {
		drv_pci_device_free_irqs(device->pci, &device->irq, 1U);
		device->irq_allocated = 0U;
	}

	/* Succeeded: the controller's interrupt is disconnected. */
	return 0;
}

/*
 * Maps the register BAR uncached and turns on memory decoding.  Bus
 * mastering stays off: the controller reads memory only while the interface
 * is open.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_init_one, the choice of the first memory BAR).
 */
static int
map_registers(
	struct rtl8168_device *device)
{
	struct drv_pci_bar bar;
	unsigned bar_count;
	unsigned index;
	int error;

	/* Brings the function to full power, where its registers answer. */
	error = drv_pci_device_set_power_state(device->pci, DRV_PCI_D0);
	if (error != 0)
		return error;

	/* Looks for the first memory BAR that is large enough to hold the registers. */
	bar_count = drv_pci_device_bar_count(device->pci);
	device->bar_index = bar_count;
	for (index = 0; index < bar_count; index++) {
		/* Reads where the BAR is and what it is. */
		error = drv_pci_device_bar(device->pci, index, &bar);
		if (error != 0)
			continue;

		/* An I/O or unimplemented BAR does not hold the registers. */
		if (bar.type != DRV_PCI_BAR_MEMORY32 && bar.type != DRV_PCI_BAR_MEMORY64)
			continue;

		/* A memory BAR too small for the registers is passed over. */
		if (bar.size < RTL8168_REGISTER_BAR_MINIMUM)
			continue;

		/* The first one that fits holds the registers. */
		device->bar_index = index;
		break;
	}

	/* Refuses a function that has no such BAR. */
	if (device->bar_index == bar_count)
		return ENODEV;

	/* Claims the register BAR. */
	error = drv_pci_device_claim_bar(device->pci, device->bar_index);
	if (error != 0)
		return error;
	device->bar_claimed = 1U;

	/* Saves the decoding and bus mastering the firmware left, for a failed attach. */
	error = drv_pci_device_save_enable_state(device->pci, &device->enable_state);
	if (error != 0)
		return error;
	device->enable_saved = 1U;

	/* Maps it uncached. */
	error = drv_pci_device_map_bar(device->pci,
				       device->bar_index,
				       DRV_PCI_MAP_READ | DRV_PCI_MAP_WRITE | DRV_PCI_MAP_NOCACHE,
				       &device->mapping);
	if (error != 0)
		return error;
	device->bar_mapped = 1U;

	/* Refuses a mapping that does not cover the registers. */
	if (device->mapping.address == NULL || device->mapping.size < RTL8168_REGISTER_BAR_MINIMUM)
		return EIO;
	device->registers = device->mapping.address;

	/* Turns on memory decoding. */
	error = drv_pci_device_enable_memory(device->pci);
	if (error != 0)
		return error;

	/* Succeeded: the registers are reachable. */
	return 0;
}

/* Finds the controller's version in the table. */
static int
identify_chip(
	struct rtl8168_device *device)
{
	const struct rtl8168_chip *chip;
	uint32_t tx_config;

	/* Reads the version from the transmit configuration and looks it up. */
	tx_config = read32(device, RTL8168_REG_TX_CONFIG);
	chip = rtl8168_chip_lookup(rtl8168_chips,
				   sizeof(rtl8168_chips) / sizeof(rtl8168_chips[0]),
				   tx_config);

	/* A version the table does not have has no known steps. */
	if (chip == NULL)
		return ENODEV;
	device->chip = chip;

	/* Succeeded: the chip's steps are known. */
	return 0;
}

/*
 * Turns off ASPM and clock power management on the controller's link.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_attach, the ASPM and CLKREQ block).
 */
static void
disable_link_power_management(
	struct rtl8168_device *device)
{
	unsigned capability;
	uint16_t control;
	int error;

	/* Finds the PCI Express capability; a device without one has no link to set. */
	error = drv_pci_device_find_capability(device->pci, RTL8168_PCI_CAPABILITY_EXPRESS, &capability);
	if (error != 0)
		return;

	/* Reads the link control register. */
	error = drv_pci_device_config_read16(device->pci,
					     capability + RTL8168_PCI_EXPRESS_LINK_CONTROL,
					     &control);
	if (error != 0)
		return;

	/* Writes it back without ASPM and clock power management. */
	control &= (uint16_t)~(RTL8168_PCI_LINK_ASPM_MASK | RTL8168_PCI_LINK_CLOCK_PM);
	(void)drv_pci_device_config_write16(device->pci,
					    capability + RTL8168_PCI_EXPRESS_LINK_CONTROL,
					    control);
}

/*
 * Masks every interrupt source and acknowledges what is pending.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_stop, the writes of RL_IMR and RL_ISR).
 */
static void
mask_interrupts(
	struct rtl8168_device *device)
{
	uint16_t status;

	/* Masks the sources. */
	write16(device, RTL8168_REG_INTERRUPT_MASK, 0U);

	/* Acknowledges whatever is already latched. */
	status = read16(device, RTL8168_REG_INTERRUPT_STATUS);
	write16(device, RTL8168_REG_INTERRUPT_STATUS, status);
}

/*
 * Resets the MAC and waits for it to finish.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_reset); Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_reset).
 */
static int
reset_controller(
	struct rtl8168_device *device)
{
	uint8_t command;
	unsigned poll;

	/* Asks the MAC to reset itself. */
	write8(device, RTL8168_REG_COMMAND, RTL8168_COMMAND_RESET);

	/* Waits for the reset to finish. */
	for (poll = 0; poll < RTL8168_RESET_POLLS; poll++) {
		kern_usleep_range(RTL8168_RESET_POLL_US, RTL8168_RESET_POLL_US);

		/* The MAC is out of reset once the bit clears. */
		command = read8(device, RTL8168_REG_COMMAND);
		if ((command & RTL8168_COMMAND_RESET) == 0)
			return 0;
	}

	/* A MAC that stays in reset is reported. */
	return ETIMEDOUT;
}

/*
 * Stops the controller: no frame accepted, the receive data path gated off,
 * the transmit queue and the FIFOs drained, the MAC reset, the interrupts
 * cleared and bus mastering turned off.
 *
 * Bus mastering goes off even when the reset does not finish, so that a
 * controller that stays active cannot read memory that is given back.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_stop); Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_rx_close, rtl_enable_rxdvgate, rtl_wait_txrx_fifo_empty).
 */
static int
stop_controller(
	struct rtl8168_device *device)
{
	uint32_t tx_config;
	uint8_t mcu;
	unsigned poll;
	int error;

	/* Stops accepting frames of every kind. */
	clear32(device, RTL8168_REG_RX_CONFIG, RTL8168_RX_CONFIG_ACCEPT_MASK);

	/* Gates the receive data path and gives the gate time to take hold. */
	set32(device, RTL8168_REG_MISC, RTL8168_MISC_RX_GATE);
	kern_usleep_range(RTL8168_GATE_SETTLE_US, RTL8168_GATE_SETTLE_US);

	/* Waits for the transmit queue to empty; a reset follows either way. */
	for (poll = 0; poll < RTL8168_DRAIN_POLLS; poll++) {
		/* The queue is drained once its flag is set. */
		tx_config = read32(device, RTL8168_REG_TX_CONFIG);
		if ((tx_config & RTL8168_TX_CONFIG_QUEUE_EMPTY) != 0)
			break;

		kern_usleep_range(RTL8168_DRAIN_POLL_US, RTL8168_DRAIN_POLL_US);
	}

	/* Waits for both FIFOs to empty; a reset follows either way. */
	for (poll = 0; poll < RTL8168_DRAIN_POLLS; poll++) {
		/* The FIFOs are drained once both flags are set. */
		mcu = read8(device, RTL8168_REG_MCU_COMMAND);
		if ((mcu & (RTL8168_MCU_RX_FIFO_EMPTY | RTL8168_MCU_TX_FIFO_EMPTY)) ==
		    (RTL8168_MCU_RX_FIFO_EMPTY | RTL8168_MCU_TX_FIFO_EMPTY))
			break;

		kern_usleep_range(RTL8168_DRAIN_POLL_US, RTL8168_DRAIN_POLL_US);
	}

	/* Resets the MAC, which stops its DMA. */
	error = reset_controller(device);

	/* Clears what the reset left latched. */
	mask_interrupts(device);

	/* Takes the controller off the bus' memory whether or not the reset finished. */
	(void)drv_pci_device_set_bus_master(device->pci, false);

	/* Reports a reset that did not finish. */
	if (error != 0)
		return error;

	/* Succeeded: the controller is idle and cannot reach memory. */
	return 0;
}

/*
 * Reads the station address the chip holds, byte by byte, and refuses one
 * that cannot be an interface's.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_attach, the read of RL_IDR0 and the bytes after it).
 */
static int
read_station_address(
	struct rtl8168_device *device)
{
	unsigned all_zero;
	unsigned all_ones;
	unsigned index;

	/* Reads the address, first byte first. */
	all_zero = 1U;
	all_ones = 1U;
	for (index = 0; index < 6U; index++) {
		device->mac[index] = read8(device, RTL8168_REG_STATION + index);

		/* Notes whether any byte rules out the all-zero or all-ones address. */
		if (device->mac[index] != 0x00U)
			all_zero = 0U;
		if (device->mac[index] != 0xffU)
			all_ones = 0U;
	}

	/* An all-zero address is a chip whose address was never loaded. */
	if (all_zero)
		return EIO;

	/* An all-ones address is a controller that does not answer. */
	if (all_ones)
		return EIO;

	/* A group address cannot name one interface. */
	if ((device->mac[0] & 0x01U) != 0)
		return EIO;

	/* Succeeded: the chip holds an address of its own. */
	return 0;
}

/*
 * Allocates the descriptor block and the buffers.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_init_one, the DMA mask; rtl8169_open, the descriptor arrays).
 */
static int
allocate_rings(
	struct rtl8168_device *device)
{
	size_t ring_bytes;
	int error;

	/* Declares the controller's DMA width, then takes the DMA its transfers go through. */
	error = drv_pci_device_set_dma_bits(device->pci, RTL8168_DMA_BITS);
	if (error != 0)
		return error;

	device->dma = drv_pci_device_dma(device->pci);
	if (device->dma == NULL)
		return ENODEV;

	/* Allocates the descriptors, transmit ring first. */
	ring_bytes = (RTL8168_TX_COUNT + RTL8168_RX_COUNT) * RTL8168_DESCRIPTOR_BYTES;
	error = drv_dma_alloc_coherent(device->dma, ring_bytes, RTL8168_RING_ALIGNMENT, &device->descriptors);
	if (error != 0)
		return error;
	device->descriptors_allocated = 1U;

	/* Allocates the transmit bounce buffers. */
	error = drv_dma_alloc_coherent(device->dma,
				       RTL8168_TX_COUNT * RTL8168_BUFFER_BYTES,
				       RTL8168_BUFFER_ALIGNMENT,
				       &device->tx_buffers);
	if (error != 0)
		return error;
	device->tx_buffers_allocated = 1U;

	/* Allocates the receive buffers. */
	error = drv_dma_alloc_coherent(device->dma,
				       RTL8168_RX_COUNT * RTL8168_BUFFER_BYTES,
				       RTL8168_BUFFER_ALIGNMENT,
				       &device->rx_buffers);
	if (error != 0)
		return error;
	device->rx_buffers_allocated = 1U;

	/* Splits the descriptor block into the two rings. */
	device->tx_ring = device->descriptors.address;
	device->rx_ring = device->tx_ring + RTL8168_TX_COUNT;
	device->tx_ring_address = device->descriptors.device_address;
	device->rx_ring_address = device->tx_ring_address + RTL8168_TX_COUNT * RTL8168_DESCRIPTOR_BYTES;

	/* Succeeded: the rings and buffers exist, unseen by the controller. */
	return 0;
}

/* Allocates one interrupt vector and connects the handler to it. */
static int
setup_interrupt(
	struct rtl8168_device *device)
{
	unsigned count;
	int error;

	/* Takes one vector, preferring MSI-X, then MSI, then the pin. */
	error = drv_pci_device_allocate_irqs(device->pci,
					     DRV_PCI_IRQ_ALLOW_MSIX | DRV_PCI_IRQ_ALLOW_MSI | DRV_PCI_IRQ_ALLOW_INTX,
					     1U,
					     1U,
					     &device->irq,
					     &count);
	if (error != 0)
		return error;

	/* Refuses an allocation that gave no vector. */
	if (count != 1U) {
		if (count != 0U)
			drv_pci_device_free_irqs(device->pci, &device->irq, count);
		return EIO;
	}
	device->irq_allocated = 1U;

	/* Connects the handler. */
	error = drv_pci_device_establish_irq(device->pci,
					     &device->irq,
					     rtl8168_interrupt,
					     device,
					     "rtl8168",
					     &device->irq_cookie);
	if (error != 0) {
		drv_pci_device_free_irqs(device->pci, &device->irq, 1U);
		device->irq_allocated = 0U;
		return error;
	}
	device->irq_established = 1U;

	/* Succeeded: the vector reaches the handler. */
	return 0;
}

/*
 * Acknowledges the controller's interrupt and, for frames sent or
 * received, holds the interrupts off and wakes the network worker.
 *
 * Runs in interrupt context.  A shared pin may call it for another
 * device's interrupt, so it reports whether the controller had one.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl8169_interrupt).
 */
static int
rtl8168_interrupt(
	void *argument)
{
	struct rtl8168_device *device;
	unsigned long irq;
	uint16_t status;
	unsigned schedule;

	/* Samples and acknowledges what the controller latched. */
	device = argument;
	schedule = 0U;
	irq = spin_lock_irqsave(&device->lock);

	status = read16(device, RTL8168_REG_INTERRUPT_STATUS);

	/* Writes the latched bits back to clear them; all ones is a device gone from the bus. */
	if (status != 0U && status != 0xffffU) {
		write16(device, RTL8168_REG_INTERRUPT_STATUS, status);

		/* Remembers a system error for the poll to report. */
		if ((status & RTL8168_INTERRUPT_SYSTEM_ERROR) != 0)
			device->system_error = 1U;

		/* Holds the interrupts off until the worker has drained the rings. */
		if (device->opened && (status & RTL8168_INTERRUPTS_RUNNING) != 0) {
			write16(device, RTL8168_REG_INTERRUPT_MASK, 0U);
			schedule = 1U;
		}
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* Nothing latched means the interrupt was another device's. */
	if (status == 0U || status == 0xffffU)
		return 0;

	/* Wakes the network worker outside the lock. */
	if (schedule)
		net_device_schedule_poll(device->net);

	/* The interrupt was the controller's. */
	return 1;
}

/* Publishes the controller as a network interface without a carrier. */
static int
publish_interface(
	struct rtl8168_device *device)
{
	unsigned index;
	int error;

	/* Names it after its slot. */
	index = (unsigned)(device - rtl8168_devices);
	device->name[0] = 'r';
	device->name[1] = 'e';
	device->name[2] = (char)('0' + index);
	device->name[3] = '\0';

	/* Takes an interface slot. */
	device->net = net_device_alloc();
	if (device->net == NULL)
		return ENOMEM;

	/* Describes an Ethernet port with the controller's address. */
	kern_memcpy(device->net->name, device->name, 4U);
	device->net->mtu = RTL8168_DEFAULT_MTU;
	device->net->mtu_max = RTL8168_DEFAULT_MTU;
	device->net->hwaddr_len = 6U;
	kern_memcpy(device->net->hwaddr, device->mac, 6U);
	device->net->flags = NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	device->net->capabilities = 0U;
	device->net->ops = &rtl8168_operations;
	device->net->driver_data = device;

	/* Publishes it, taking the interface slot back when that fails. */
	error = net_device_create(device->net);
	if (error != 0) {
		net_device_destroy(device->net);
		device->net = NULL;
		return error;
	}

	/* Succeeded: the interface exists. */
	return 0;
}

/*
 * Opens the interface.
 *
 * The controller is not brought up yet, so the interface cannot be opened.
 */
static int
rtl8168_open(
	struct net_device *net)
{
	UNUSED_PARAMETER(net);

	/* Reports that there is no way to open the interface yet. */
	return ENODEV;
}

/*
 * Closes the interface: no more interrupts, the receiver and the
 * transmitter stopped, the MAC reset and the controller taken off the bus'
 * memory, and the packets the transmit ring held freed.  The rings stay.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_stop).
 */
static void
rtl8168_close(
	struct net_device *net)
{
	struct rtl8168_device *device;
	struct packet_buf *done;
	unsigned long irq;
	unsigned slot;
	int error;

	/* Closes the producers' gate and masks the interrupts. */
	device = net->driver_data;
	irq = spin_lock_irqsave(&device->lock);

	device->opened = 0U;
	write16(device, RTL8168_REG_INTERRUPT_MASK, 0U);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Stops the receiver and the transmitter and waits for the DMA to stop. */
	error = stop_controller(device);
	if (error != 0) {
		/*
		 * The controller may still read the packets it was given in
		 * place, so they are left where they are rather than freed.
		 */
		kern_logf("rtl8168: %s reset at close timed out\n", device->name);
		return;
	}

	/* Takes the packets the descriptors still held, as the DMA has stopped. */
	irq = spin_lock_irqsave(&device->lock);

	/* Puts each packet still held in place on the list to free. */
	for (slot = 0; slot < RTL8168_TX_COUNT; slot++) {
		/* A slot with a bounce copy or nothing has no packet to free. */
		if (device->tx_packets[slot] == NULL)
			continue;

		/* Moves the packet onto the list to free and empties the slot. */
		device->tx_packets[slot]->next = device->tx_done;
		device->tx_done = device->tx_packets[slot];
		device->tx_packets[slot] = NULL;
	}

	/* Takes the whole list for freeing outside the lock. */
	done = take_tx_done_locked(device);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Frees them outside the lock. */
	free_tx_done(done);
}

/*
 * Hands one frame to the transmit ring.
 *
 * The ring is not running yet, so no frame is accepted.
 */
static int
rtl8168_transmit(
	struct net_device *net,
	struct packet_buf *packet)
{
	UNUSED_PARAMETER(net);
	UNUSED_PARAMETER(packet);

	/* Reports that there is no transmit ring to hand the frame to. */
	return ENODEV;
}

/*
 * Reclaims sent frames and takes received ones.
 *
 * The rings are not running yet, so there is nothing to take.
 */
static unsigned
rtl8168_poll(
	struct net_device *net,
	unsigned budget)
{
	UNUSED_PARAMETER(net);
	UNUSED_PARAMETER(budget);

	/* Reports that no frame was taken. */
	return 0U;
}

/*
 * Takes the list of the packets whose frames the controller has finished,
 * for the caller to free once it has released the lock.  The caller holds
 * the lock.
 */
static struct packet_buf *
take_tx_done_locked(
	struct rtl8168_device *device)
{
	struct packet_buf *list;

	/* The whole list, the device's emptied. */
	list = device->tx_done;
	device->tx_done = NULL;

	/* Succeeded: the list, or none. */
	return list;
}

/* Frees a list of packets linked by next. */
static void
free_tx_done(
	struct packet_buf *list)
{
	struct packet_buf *next;

	/* Frees each packet in turn. */
	while (list != NULL) {
		next = list->next;
		list->next = NULL;
		packet_buf_free(list);
		list = next;
	}
}

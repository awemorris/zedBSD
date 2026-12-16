/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The binding of the StarFive VisionFive 2 board.
 *
 * The console is the text console over the loader's screen and the UART
 * the firmware's console uses: what it writes goes to both, and what the
 * UART receives, by its interrupt, is typed into it beside USB keyboards.
 * The board publishes one boot device: the initial ramdisk the loader read,
 * when there is one, and otherwise the SD card.  The ramdisk holds a disk
 * image laid out like a Raspberry Pi 4's SD card, a FAT boot partition
 * first and the UFS root beside it, so the kernel's root search finds the
 * root as it does there.  An SD card booted without a ramdisk carries its
 * root as a UFS partition of its own, which the boot parameters name.
 * Halting, rebooting and powering off go through the hardware layer.
 * The firmware turns the power off by writing the PMIC over an I2C
 * controller it leaves to the operating system, so the boot sets that
 * controller up; a board without it stops every hart instead and waits
 * for its power to be removed.  The reboot arms the watchdog first, in
 * case the firmware's reset does not come.
 *
 * The screen the firmware left on, when the loader handed one over, is
 * the hardware layer's: it draws the console there.  The binding only
 * reads the screen's named values and checks them, for the graphics
 * driver that will take the screen over.
 *
 * The SoC's system control blocks, clock and reset generators and pin
 * controllers are brought up from the device tree before any device, so
 * the devices' drivers can switch their own clocks, resets and pins.  The
 * boot log shows the PLLs' and the SD card clock's rates and the card
 * detect pin, for comparing with what the firmware set.
 *
 * The SD card slot's card is published as the disk mmcblk0 beside the
 * ramdisk, and is the boot device when there is no ramdisk.  Once
 * interrupts are on, the boot log lists the card's partitions.
 *
 * The two Ethernet ports are published as the network interfaces en0
 * (the first, GMAC0) and en1 (the second, GMAC1).
 *
 * The GPU core is brought up as far as reading its identity, from the
 * board's own description of it unless the device tree enables a node.
 * The display controller the loader left on is then read, from the
 * board's description of it or the tree's node, to decide whether its
 * screen can be taken over; nothing of it is changed.
 *
 * The console is the serial teletype with one operation added: a fatal
 * stop puts the display controller's plane back on the loader's screen,
 * where the hardware layer draws the console's text, in case a graphics
 * program had the controller show a buffer of its own.
 *
 * Once a GPU has flipped its first image the console leaves the screen
 * for good: the kernel publishes its own character path, which writes the
 * firmware console's UART, so the hardware layer neither draws on the
 * screen nor calls the firmware again; the serial line carries on, and a
 * fatal stop takes no display back.  Without that UART the console stays
 * as it is.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <hal/hal.h>
#include <drivers/disklabel/disklabel.h>
#include <drivers/generic/fdt.h>
#include <drivers/generic/ramdisk.h>
#include <drivers/generic/boot-fb.h>
#include <drivers/generic/fb-text.h>
#include <drivers/generic/serial-console.h>
#include <drivers/platform/visionfive2/vf2-crg.h>
#if CONFIG_DRIVER_VF2_ETHERNET
#include <drivers/platform/visionfive2/vf2-ethernet.h>
#endif
#if CONFIG_DRIVER_VF2_GPU_VPU
#include <drivers/platform/visionfive2/vf2-gpu.h>
#include <drivers/platform/visionfive2/vf2-pmu.h>
#include "drivers/gpu/powervr/powervr.h"
#endif
#if CONFIG_DRIVER_VF2_GPU_VPU || CONFIG_DRIVER_VF2_VPU_PROBE
#include "drivers/platform/visionfive2/vf2-vpu.h"
#endif
#include <drivers/platform/visionfive2/vf2-mmc.h>
#include <drivers/platform/visionfive2/vf2-pcie.h>
#include <drivers/platform/visionfive2/vf2-pinctrl.h>
#include <drivers/platform/visionfive2/vf2-pwmdac.h>
#ifdef CONFIG_VF2_DMA_TEST
#include <drivers/platform/visionfive2/vf2-dmatest.h>
#endif
#include <drivers/platform/visionfive2/vf2-syscon.h>
#include <drivers/serial/ns16550.h>
#include <drivers/serial/uart-line.h>
#include <kern/boot.h>
#include <kern/clock.h>
#include <kern/device-io.h>
#include <kern/disk.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/partition.h>
#include <kern/text-display.h>
#include <kern/platform.h>
#include <kern/pmem.h>
#include <kern/tty.h>
#include <uapi/errno.h>

/* The block size the ramdisk is cut into; a disk image is laid out in it. */
#define VF2_BLOCK_SIZE		512U

/* The BIOS-style id the boot device has, the one the handoff names. */
#define VF2_BOOT_ID		0x80U

/* The bytes of one pixel of the screen the hardware layer names. */
#define VF2_PIXEL_BYTES		4U

/*
 * The watchdog the reboot arms as its fallback: its registers, the key
 * that unlocks them, the bits that start the counter and let its expiry
 * reset the SoC, and its count, one second of the 24 MHz oscillator (the
 * SoC resets when the count runs out a second time).
 *
 * Values referenced:
 * Linux v6.12 drivers/watchdog/starfive-wdt.c (starfive_wdt_jh7110_variant:
 * load 0x0, control 0x8 with the enable in bit 0 and the reset enable in
 * bit 1, interrupt clear 0xc, lock 0xc00 and its unlock key 0x1acce551;
 * starfive_wdt_set_timeout: unlock, disable, load, enable, lock; the
 * counter's clock is the oscillator) and
 * arch/riscv/boot/dts/starfive/jh7110.dtsi (watchdog@13070000).
 */
#define VF2_WDT_LOAD		0x000U
#define VF2_WDT_CONTROL		0x008U
#define VF2_WDT_CLEAR		0x00cU
#define VF2_WDT_LOCK		0xc00U
#define VF2_WDT_UNLOCK_KEY	0x1acce551U
#define VF2_WDT_ENABLE		0x1U
#define VF2_WDT_RESET_ENABLE	0x2U
#define VF2_WDT_COUNT		24000000U
#define VF2_WDT_BLOCK_SIZE	0x1000U

/* How long the panic reset waits for the console UART's FIFO to empty, in milliseconds. */
#define VF2_PANIC_DRAIN_MS	5U

/*
 * The I2C controller the PMIC is on, a Synopsys DesignWare APB I2C core:
 * the registers the board sets it up and reads the PMIC through, and
 * their bits.
 *
 * Values referenced:
 * Linux v6.12 drivers/i2c/busses/i2c-designware-core.h (the register
 * offsets below; IC_CON's master bit 0, standard speed 1 in bits 1 and 2,
 * restart enable bit 5 and slave disable bit 6; IC_DATA_CMD's read bit 8
 * and stop bit 9; IC_STATUS's receive FIFO not empty bit 3; the transmit abort bit 6 of IC_RAW_INTR_STAT; the
 * component type 0x44570140; the receive hold in bits 16 to 23 of
 * IC_SDA_HOLD).
 */
#define VF2_I2C_CON			0x00U
#define VF2_I2C_TAR			0x04U
#define VF2_I2C_DATA_CMD		0x10U
#define VF2_I2C_SS_SCL_HCNT		0x14U
#define VF2_I2C_SS_SCL_LCNT		0x18U
#define VF2_I2C_INTR_MASK		0x30U
#define VF2_I2C_RAW_INTR_STAT		0x34U
#define VF2_I2C_CLR_INTR		0x40U
#define VF2_I2C_ENABLE			0x6cU
#define VF2_I2C_STATUS			0x70U
#define VF2_I2C_SDA_HOLD		0x7cU
#define VF2_I2C_TX_ABRT_SOURCE		0x80U
#define VF2_I2C_ENABLE_STATUS		0x9cU
#define VF2_I2C_COMP_TYPE		0xfcU
#define VF2_I2C_COMP_TYPE_VALUE		0x44570140U
#define VF2_I2C_CON_MASTER		0x01U
#define VF2_I2C_CON_SPEED_STANDARD	0x02U
#define VF2_I2C_CON_RESTART_ENABLE	0x20U
#define VF2_I2C_CON_SLAVE_DISABLE	0x40U
#define VF2_I2C_DATA_CMD_READ		0x100U
#define VF2_I2C_DATA_CMD_STOP		0x200U
#define VF2_I2C_STATUS_RX_NOT_EMPTY	0x08U
#define VF2_I2C_INTR_TX_ABORT		0x40U
#define VF2_I2C_SDA_HOLD_RX_MASK	0xffff0000U
#define VF2_I2C_BLOCK_SIZE		0x1000U

/*
 * The standard mode (100 kHz) timing the SCL counts are worked out from,
 * in nanoseconds: the high time with the hold of a start, the low time,
 * and the fall time assumed when the tree gives none; and the counts'
 * register limit.  The counts are the controller clock times the time
 * plus the line's fall time, less 3 for the high count and 1 for the low
 * count, as the controller adds those cycles itself.
 *
 * Values referenced:
 * Linux v6.12 drivers/i2c/busses/i2c-designware-master.c
 * (i2c_dw_set_timings_master: 4000 ns and 4700 ns, a 300 ns fall time by
 * default) and i2c-designware-common.c (i2c_dw_scl_hcnt with its
 * default rule, less 3; i2c_dw_scl_lcnt, less 1),
 * i2c-designware-platdrv.c (the data hold time in clock cycles, rounded
 * to the nearest) and i2c-designware-core.h (the counts kept as 16-bit
 * values).
 */
#define VF2_I2C_SS_HIGH_NS		4000U
#define VF2_I2C_SS_LOW_NS		4700U
#define VF2_I2C_DEFAULT_FALL_NS		300U
#define VF2_I2C_HCNT_LESS		3U
#define VF2_I2C_LCNT_LESS		1U
#define VF2_I2C_COUNT_MAX		0xffffU

/* How long one step of a PMIC transfer may take before it counts as failed, in microseconds. */
#define VF2_I2C_STEP_US			10000U

/* The largest 7-bit I2C address. */
#define VF2_I2C_ADDRESS_MAX		0x7fU

/* Nanoseconds in a second, for turning times into clock cycles. */
#define VF2_NS_PER_SECOND		1000000000U

/*
 * The PMIC register the firmware's power-off and reset write: bit 7
 * turns every output off, and the firmware's cold reboot sets bit 6 with
 * it.  The board only reads it, to check that the PMIC answers.
 *
 * Values referenced:
 * Linux v6.12 include/linux/mfd/axp20x.h (AXP15060_PWR_DISABLE_DOWN_SEQ
 * 0x32) and drivers/mfd/axp20x.c (axp20x_power_off: AXP20X_OFF, bit 7);
 * OpenSBI v1.3 platform/generic/starfive/jh7110.c (AXP15060_POWER_REG
 * 0x32, AXP15060_POWER_OFF_BIT bit 7, AXP15060_RESET_BIT bit 6).
 */
#define VF2_PMIC_POWER_REGISTER		0x32U

/* Marks a parameter that the kernel's platform interface passes but this board does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * Whether the board's devices snoop the CPU caches when the device tree
 * does not say.
 *
 * The JH7110's device tree marks no device non-coherent, and its L2 cache
 * controller offers no maintenance for device memory, which points to
 * coherent DMA; the board's DMA glue passes this to drv_fdt_dma_coherent()
 * as the default.
 */
#define VF2_DMA_DEFAULT_COHERENT	1

/* The SD card slot's controller, whose clock and card detect are logged. */
#define VF2_SD_REGISTERS	0x16020000ULL

/* The AXI configuration bus clock's number in the SYS clock generator. */
#define VF2_AXI_CONFIG_CLOCK	7U

/* The SD card clock's number in the SYS clock generator. */
#define VF2_SD_CARD_CLOCK	94U

#if CONFIG_DRIVER_VF2_GPU_VPU
/*
 * Where the GPU core is: the board's device tree usually has no node for
 * it, so the board describes it itself.
 *
 * Values referenced:
 * StarFive JH7110 TRM Preliminary V2, Table 2-4 System Memory Map (the
 * GPU at 0x1800_0000, 1 MB) and Table 2-3 System Interrupt Connections
 * (gpu_os_irq is global interrupt 77, which the PLIC numbers 82, five
 * above, as for the board's other devices); StarFive Linux
 * JH7110_VisionFive2_6.12.y_devel 4cecf169f38e
 * arch/riscv/boot/dts/starfive/jh7110.dtsi (gpu@18000000, interrupts 82).
 */
static const struct drv_vf2_gpu_place vf2_gpu_builtin = {
	0x18000000ULL,
	0x100000ULL,
	82U
};

#if CONFIG_DRIVER_VF2_GPU_VPU || CONFIG_DRIVER_VF2_VPU_PROBE
/*
 * Where the video decoder is: the vendor's device tree ships its node
 * disabled and mainline's has none, so the board describes it itself.
 *
 * Values referenced:
 * StarFive Linux JH7110_VisionFive2_6.12.y_devel 4cecf169f38e
 * arch/riscv/boot/dts/starfive/jh7110.dtsi (vpu_dec@130a0000: 64 KiB of
 * registers, interrupts 13).
 */
static const struct drv_vf2_vpu_place vf2_vpu_builtin = {
	0x130a0000ULL,
	0x10000ULL,
	13U
};
#endif

/*
 * Where the display controller is: the board's device tree usually has no
 * enabled node for it, so the board describes it itself.
 *
 * Values referenced:
 * StarFive Linux JH7110_VisionFive2_6.12.y_devel 4cecf169f38e
 * arch/riscv/boot/dts/starfive/jh7110.dtsi (dc8200@29400000: the
 * identity window 0x2940_0000 of 0x100 bytes, the display window
 * 0x2940_0800 of 0x2000 bytes, interrupts 95).
 */
static const struct drv_powervr_dc_place vf2_dc_builtin = {
	0x29400000ULL,
	0x100ULL,
	0x29400800ULL,
	0x2000ULL,
	95U
};

/*
 * The clocks the display controller's registers need, in the order a bus
 * access passes them: the SYS generator's display bus gates, then the
 * VOUT generator's gates of the controller and of the HDMI panel's pixel
 * clock.
 *
 * Values referenced:
 * Linux v6.12 include/dt-bindings/clock/starfive,jh7110-crg.h
 * (JH7110_SYSCLK_NOC_BUS_DISP_AXI 60, JH7110_SYSCLK_VOUT_TOP_AHB 61,
 * JH7110_SYSCLK_VOUT_TOP_AXI 62, JH7110_VOUTCLK_DC8200_AXI 4,
 * JH7110_VOUTCLK_DC8200_CORE 5, JH7110_VOUTCLK_DC8200_AHB 6,
 * JH7110_VOUTCLK_DC8200_PIX0 7); StarFive Linux
 * JH7110_VisionFive2_6.12.y_devel 4cecf169f38e
 * arch/riscv/boot/dts/starfive/jh7110.dtsi (dc8200's clocks).
 */
struct vf2_dc_gate {
	struct drv_vf2_clock clock;
	const char *name;
};

static const struct vf2_dc_gate vf2_dc_gates[] = {
	{ { DRV_VF2_CRG_SYS, 60U }, "noc_bus_disp_axi" },
	{ { DRV_VF2_CRG_SYS, 61U }, "vout_top_ahb" },
	{ { DRV_VF2_CRG_SYS, 62U }, "vout_top_axi" },
	{ { DRV_VF2_CRG_VOUT, 4U }, "dc8200_axi" },
	{ { DRV_VF2_CRG_VOUT, 5U }, "dc8200_core" },
	{ { DRV_VF2_CRG_VOUT, 6U }, "dc8200_ahb" },
	{ { DRV_VF2_CRG_VOUT, 7U }, "dc8200_pix0" }
};

/*
 * Where the HDMI transmitter and the display subsystem's control block
 * are, for a boot whose display driver lights the output itself.
 *
 * Values referenced:
 * StarFive Linux JH7110_VisionFive2_6.12.y_devel 4cecf169f38e
 * arch/riscv/boot/dts/starfive/jh7110.dtsi (hdmi@29590000, 0x4000 bytes;
 * dssctrl@295b0000, 0x90 bytes).
 */
#define VF2_HDMI_BASE		0x29590000ULL
#define VF2_HDMI_SIZE		0x4000ULL
#define VF2_DSS_BASE		0x295b0000ULL
#define VF2_DSS_SIZE		0x90ULL

/*
 * The clocks the display controller and the HDMI transmitter run on when
 * the board powers the output up itself, in the order they are started:
 * the SYS generator's display source and bus gates and the HDMI audio
 * master clock, then the VOUT generator's controller, pixel, LCD and HDMI
 * gates.
 *
 * Values referenced:
 * Linux v6.12 include/dt-bindings/clock/starfive,jh7110-crg.h
 * (JH7110_SYSCLK_VOUT_SRC 58, JH7110_SYSCLK_NOC_BUS_DISP_AXI 60,
 * JH7110_SYSCLK_VOUT_TOP_AHB 61, JH7110_SYSCLK_VOUT_TOP_AXI 62,
 * JH7110_SYSCLK_VOUT_TOP_HDMITX0_MCLK 63, JH7110_VOUTCLK_DC8200_AXI 4 to
 * JH7110_VOUTCLK_DC8200_PIX1 8, JH7110_VOUTCLK_DOM_VOUT_TOP_LCD 9,
 * JH7110_VOUTCLK_HDMI_TX_MCLK 15 to JH7110_VOUTCLK_HDMI_TX_SYS 17);
 * StarFive Linux JH7110_VisionFive2_6.12.y_devel 4cecf169f38e
 * arch/riscv/boot/dts/starfive/jh7110.dtsi (dc8200's and hdmi's clocks).
 */
static const struct vf2_dc_gate vf2_dc_start_gates[] = {
	{ { DRV_VF2_CRG_SYS, 58U }, "vout_src" },
	{ { DRV_VF2_CRG_SYS, 60U }, "noc_bus_disp_axi" },
	{ { DRV_VF2_CRG_SYS, 61U }, "vout_top_ahb" },
	{ { DRV_VF2_CRG_SYS, 62U }, "vout_top_axi" },
	{ { DRV_VF2_CRG_SYS, 63U }, "hdmitx0_mclk" },
	{ { DRV_VF2_CRG_VOUT, 4U }, "dc8200_axi" },
	{ { DRV_VF2_CRG_VOUT, 5U }, "dc8200_core" },
	{ { DRV_VF2_CRG_VOUT, 6U }, "dc8200_ahb" },
	{ { DRV_VF2_CRG_VOUT, 7U }, "dc8200_pix0" },
	{ { DRV_VF2_CRG_VOUT, 8U }, "dc8200_pix1" },
	{ { DRV_VF2_CRG_VOUT, 9U }, "vout_top_lcd" },
	{ { DRV_VF2_CRG_VOUT, 15U }, "hdmi_tx_mclk" },
	{ { DRV_VF2_CRG_VOUT, 16U }, "hdmi_tx_bclk" },
	{ { DRV_VF2_CRG_VOUT, 17U }, "hdmi_tx_sys" }
};

/*
 * The reset lines released when the board powers the output up itself:
 * the SYS generator's display source and bus, then the VOUT generator's
 * controller lines and the HDMI transmitter's.
 *
 * Values referenced:
 * Linux v6.12 include/dt-bindings/reset/starfive,jh7110-crg.h
 * (JH7110_SYSRST_VOUT_TOP_SRC 43, JH7110_SYSRST_NOC_BUS_DISP_AXI 26,
 * JH7110_VOUTRST_DC8200_AXI 0, _AHB 1, _CORE 2,
 * JH7110_VOUTRST_HDMI_TX_HDMI 9).
 */
static const struct drv_vf2_reset vf2_dc_start_resets[] = {
	{ DRV_VF2_CRG_SYS, 43U },
	{ DRV_VF2_CRG_SYS, 26U },
	{ DRV_VF2_CRG_VOUT, 0U },
	{ DRV_VF2_CRG_VOUT, 1U },
	{ DRV_VF2_CRG_VOUT, 2U },
	{ DRV_VF2_CRG_VOUT, 9U }
};

/*
 * What a fatal stop calls to put the display back on the loader's screen.
 *
 * Set once by probe_display_controller() on the boot CPU when the display
 * driver read the controller, and not changed afterwards; NULL while no
 * display is to be taken back.
 */
static void (*vf2_fatal_display)(void);
#endif

/*
 * What the board gives the console: the UART when it was found, and the
 * fatal stop's return of the display to the loader's screen.  Filled once
 * by start_console() before the console starts and not changed
 * afterwards.
 */
static struct drv_fb_text_board vf2_console_board;

/*
 * The ramdisk's disk, published by kern_platform_init() and kept for the
 * life of the system; NULL when the loader read no ramdisk.
 */
static struct disk *ramdisk;

/*
 * The device tree, kept once probe_soc() has brought the SoC's blocks up
 * from it.  The tree's blob is the hardware layer's and lives as long as
 * the system.
 */
static struct drv_fdt soc_tree;

/* Nonzero once probe_soc() has filled soc_tree; never cleared. */
static int soc_ready;

/*
 * The watchdog's registers, which the reboot arms before it asks the
 * firmware for the reset.
 *
 * The firmware on the board (OpenSBI 1.2 of the vendor's) resets the
 * board through the PMIC, over the bus prepare_pmic_bus() sets up; when
 * that bus is not set up its call never returns, leaving every hart
 * stopped, and the watchdog's reset then restarts the SoC.  Mapped by
 * prepare_reset_watchdog() on the boot CPU, with the watchdog's clocks on
 * and its resets released, and kept for the life of the system; NULL
 * when the tree has no watchdog or it could not be brought up, and the
 * reboot then relies on the firmware alone.
 */
static volatile uint8_t *reset_watchdog;

/*
 * The I2C controller the PMIC is on, set up as the firmware's power-off
 * needs it, and the PMIC's address on it.
 *
 * The firmware turns the power off by writing the PMIC over this bus,
 * but its I2C code only names the PMIC and enables the controller: the
 * controller's mode and SCL counts are left to the operating system, and
 * so is its reset, which U-Boot asserts when it hands over.  Without the
 * controller set up, the firmware's call never returns.
 *
 * Values referenced:
 * OpenSBI v1.3 platform/generic/starfive/jh7110.c (pm_system_reset: the
 * I2C bus clock turned on when it reads 0, the device power domains off,
 * then the PMIC register read and written back; sbi_hart_hang on any
 * failure) and lib/utils/i2c/dw_i2c.c (the transfers write only IC_ENABLE,
 * IC_TAR and IC_DATA_CMD); StarFive's VisionFive 2 OpenSBI tree
 * (JH7110_VisionFive2_devel, the same code on its 1.2); U-Boot
 * drivers/i2c/designware_i2c.c (designware_i2c_remove asserts the reset
 * and stops the clock, run before the OS starts by DM_FLAG_OS_PREPARE).
 */
struct vf2_pmic_bus {
	volatile uint8_t *registers;
	uint32_t pmic_address;
	uint32_t high_count;
	uint32_t low_count;
	uint32_t hold_count;
};

/*
 * The PMIC's bus as prepare_pmic_bus() found and set it up on the boot
 * CPU, kept for the life of the system; registers is NULL when the tree
 * has no PMIC or its bus could not be brought up, and the power-off then
 * stops the harts without asking the firmware.
 */
static struct vf2_pmic_bus pmic_bus;

/*
 * The UART the firmware's console uses (/chosen/stdout-path), mapped by
 * probe_soc() on the boot CPU and kept for the life of the system;
 * console_uart_present says it was found, and neither changes afterwards.
 */
static struct drv_ns16550 console_uart;
static int console_uart_present;

/*
 * The SD card's disk, published by kern_platform_init() and kept for the
 * life of the system; NULL when the slot is empty or the card failed.
 */
static struct disk *sd_card;

/*
 * The SD card's partitions as the boot log lists them.  Used only by
 * describe_sd_partitions(), once, during the boot; it is file-scope to
 * keep the table off the stack.
 */
static struct partition sd_partitions[PARTITION_MAX];

static int publish_ramdisk(void);
static void describe_framebuffer(void);
static void probe_soc(void);
static void prepare_reset_watchdog(const struct drv_fdt *fdt);
static void arm_reset_watchdog(void);
static void drain_console_uart(void);
static void prepare_pmic_bus(const struct drv_fdt *fdt);
static int configure_pmic_bus(void);
static int read_pmic(uint32_t pmic_register, uint32_t *value);
static int stop_pmic_bus(void);
static int wait_pmic_bus(uint32_t offset, uint32_t mask, uint32_t wanted);
static void describe_clocks(void);
static void describe_card_detect(const struct drv_fdt *fdt);
static void attach_sd_card(void);
#if CONFIG_DRIVER_VF2_ETHERNET
static void attach_ethernet(void);
#endif
static void describe_sd_partitions(void);
static void reveal_fatal(void);
static void probe_console_uart(const struct drv_fdt *fdt);
static void start_console(void);
static void console_uart_putc(int character);
#if CONFIG_DRIVER_VF2_GPU_VPU
static void probe_display_controller(const struct drv_fdt *fdt);
static int check_display_clocks(void);
static void light_display(const struct drv_powervr_dc_place *place);
static int start_display_gates(enum drv_vf2_crg crg);
static int release_display_resets(enum drv_vf2_crg crg);
static void describe_display_power(void);
static int power_display(void);
#endif

/*
 * Publishes the boot device of the VisionFive 2: the ramdisk, or the SD
 * card when the loader read no ramdisk.
 *
 * Returns the number of devices published.
 */
size_t
kern_platform_init(
	const struct kern_boot_handoff *handoff,
	struct kern_boot_device *devices,
	size_t capacity)
{
	struct kern_boot_device *device;
	size_t index;
	int error;

	/* Rejects a handoff that is not the common record. */
	if (handoff == NULL || devices == NULL || capacity == 0)
		return 0;
	if (handoff->magic != KERN_HANDOFF_MAGIC)
		return 0;
	if (handoff->version != KERN_HANDOFF_VERSION_MULTIBOOT)
		return 0;
	if (handoff->size < sizeof(*handoff))
		return 0;

	/* Reads and checks the screen the firmware left on, for the boot log. */
	describe_framebuffer();

	/* Brings up the SoC's clocks, resets and pins for the devices. */
	probe_soc();

	/* Publishes the console over the loader's screen and the UART probe_soc() found. */
	start_console();

	/*
	 * Selects the partition scheme that tells GPT from MBR: the ramdisk's
	 * image is an MBR disk, the SD card's UEFI image a GPT disk.
	 */
	partition_set_scheme(&drv_partition_scheme_pcat_auto);

	/* Starts the disk registry empty, before any disk is published. */
	disk_registry_reset();

	/* Publishes the ramdisk, the boot device. */
	error = publish_ramdisk();

	/* Publishes the SD card beside it. */
	attach_sd_card();

#if CONFIG_DRIVER_VF2_ETHERNET
	/* Publishes the Ethernet ports. */
	attach_ethernet();
#endif

	/* Without the ramdisk the SD card is the boot device, if there is one. */
	if (error != 0 && sd_card == NULL)
		return 0;

	/* Says which disk the boot device is when there is no ramdisk. */
	if (error != 0)
		kern_logf("visionfive2: no ramdisk; the boot device is %s\n", sd_card->d_name);

	/* Describes the boot device the handoff names. */
	device = &devices[0];
	device->device_class = KERN_DEV_SD;
	device->display_index = 0;
	device->bios_id = VF2_BOOT_ID;
	device->flags = KERN_DEV_PRESENT;
	if (handoff->boot_bios_id == VF2_BOOT_ID)
		device->flags |= KERN_DEV_BOOT_ORIGIN;
	device->sector_size = VF2_BLOCK_SIZE;
	device->cylinders = 0;
	device->heads = 0;
	device->sectors = 0;
	device->controller_location = 0;

	/* Clears the record's reserved bytes. */
	for (index = 0; index < sizeof(device->reserved); index++)
		device->reserved[index] = 0;

	/* Succeeded: the single published device. */
	return 1;
}

/*
 * Finishes device discovery once interrupts are enabled: lists the SD
 * card's partitions and looks behind the PCIe root ports.
 */
void
kern_platform_refresh_devices(
	const struct kern_boot_device *devices,
	size_t count)
{
	UNUSED_PARAMETER(devices);
	UNUSED_PARAMETER(count);

	/* Lists the SD card's partitions. */
	describe_sd_partitions();

	/* Looks behind the USB root ports and publishes the NVMe namespaces. */
	drv_vf2_pcie_refresh();
}

/*
 * Starts the console's input: USB keyboards, and what the console's UART
 * receives.
 */
int
kern_platform_input_init(
	void)
{
	struct drv_vf2_clock baud_clock;
	uint64_t baud_rate;
	uint32_t clock_hz;
	uint32_t fallback_baud;
	int error;

	/* Lets USB keyboards type into the console. */
	drv_vf2_pcie_input_ready();

	/* A tree without the console's UART leaves the keyboards alone. */
	if (!console_uart_present)
		return 0;

	/* Has the UART's receive interrupt feed the console. */
	error = drv_ns16550_start_input(&console_uart, drv_serial_console_receive);
	if (error != 0) {
		kern_logf("visionfive2: serial input unavailable (%d)\n", error);
		return error;
	}

	/*
	 * Finds the clock the UART's divisor divides: the tree gives none, and
	 * the clock generator is initialized only after the UART is mapped, so
	 * it is asked now.  A tree or generator that cannot say leaves the
	 * line's speed unchangeable rather than guessed.
	 */
	clock_hz = 0U;
	if (soc_ready) {
		error = drv_vf2_clock_lookup(&soc_tree, console_uart.node, "baudclk", &baud_clock);
		if (error == 0) {
			error = drv_vf2_clock_get_rate(&baud_clock, &baud_rate);
			if (error == 0 && baud_rate <= 0xffffffffULL)
				clock_hz = (uint32_t)baud_rate;
		}
	}

	/* Takes the speed the tree names for the line as the one to report until it can be read. */
	fallback_baud = 0U;
	if (soc_ready)
		fallback_baud = drv_fdt_stdout_baud(&soc_tree);

	/* Takes the default speed when the tree names none. */
	if (fallback_baud == 0U)
		fallback_baud = DRV_UART_BAUD_DEFAULT;

	/* Shows the console's terminals the serial line, so that they can read and change its settings. */
	drv_ns16550_line_init(&console_uart, clock_hz, fallback_baud);
	tty_console_set_line(&drv_ns16550_line_ops, &console_uart);

	/* Succeeded: the serial line and USB keyboards type into the console. */
	return 0;
}

/*
 * Resolves the published boot device to the ramdisk, or to the SD card
 * when there is no ramdisk.
 */
struct disk *
kern_platform_block_device(
	const struct kern_boot_device *device)
{
	/* Only the boot device has a disk. */
	if (device == NULL || device->device_class != KERN_DEV_SD)
		return NULL;

	/* The ramdisk, when the loader read one. */
	if (ramdisk != NULL)
		return ramdisk;

	/* Succeeded: the SD card, or none when the slot is empty. */
	return sd_card;
}

/*
 * Writes a debug string to the early console.
 */
void
kern_platform_debug_write(
	const char *text)
{
	void (*console)(int character);

	/* Ignores a missing string. */
	if (text == NULL)
		return;

	/*
	 * Writes nothing once the kernel's console is published: the log
	 * already wrote the record there, UART included.
	 */
	console = __atomic_load_n(&kernel_putc, __ATOMIC_ACQUIRE);
	if (console != NULL)
		return;

	/* Emits every byte through the hardware layer. */
	while (*text != '\0') {
		hal_putc((unsigned char)*text);
		text++;
	}
}

/*
 * Halts the machine permanently.
 */
void
kern_platform_halt(
	void)
{
	/* Halts with interrupts disabled. */
	(void)hal_irq_disable();
	for (;;)
		hal_halt();
}

/*
 * Turns the power off through the firmware, which writes the PMIC, once
 * the PMIC's bus is set up for it.  Without the bus, or when the
 * firmware's call returns, every hart stops with interrupts off, and the
 * board waits in that state for its power to be removed.
 */
int
kern_platform_poweroff(
	void)
{
	int error;

	/* Sets the bus up again in case it was changed since the boot, and checks it answers. */
	error = ENODEV;
	if (pmic_bus.registers != NULL)
		error = configure_pmic_bus();

	/* Asks the firmware to turn the power off; it does not return when it can. */
	if (error == 0) {
		kern_logf("visionfive2: turning the power off; if it stays on, the board is stopped and the power can be removed\n");
		hal_poweroff();
	} else {
		kern_logf("visionfive2: the power cannot be turned off from here (%d); the board is stopped and the power can be removed\n",
			  error);
	}

	/* Stops every hart for good: the firmware's call either never runs or did not return. */
	hal_cpu_panic_all();
}

/*
 * Reboots the machine through the firmware, with the watchdog armed to
 * reset the SoC when the firmware's reset does not.
 */
void
kern_platform_reboot(
	void)
{
	/* Arms the fallback first: the firmware's call may never return. */
	arm_reset_watchdog();

	/* Halts in case the reset request returns; the watchdog then resets the SoC. */
	hal_reset();
	for (;;)
		hal_halt();
}

/*
 * Resets the machine after a panic: arms the watchdog as the fallback,
 * then asks the firmware.  It takes no lock and writes no log.
 */
void
kern_platform_panic_reset(
	void)
{
	/* Lets the UART's FIFO send the last lines of the report before the reset cuts them. */
	drain_console_uart();

	/* Arms the fallback first: the firmware's call may never return. */
	arm_reset_watchdog();

	/* Halts with interrupts disabled in case the reset request returns; the watchdog then resets the SoC. */
	hal_reset();
	(void)hal_irq_disable();
	for (;;)
		hal_halt();
}

/*
 * Publishes the initial ramdisk the loader read as a disk.
 *
 * Returns 0, ENOENT when the loader read none, or another errno.
 */
static int
publish_ramdisk(
	void)
{
	const uint64_t *initrd_range;
	uint64_t physical;
	uint64_t size;
	uint8_t *first;
	uint8_t *last;
	int error;

	/* Finds the ramdisk's physical range; none means no boot device. */
	initrd_range = hal_get_arch_handoff("riscv64.initrd");
	if (initrd_range == NULL)
		return ENOENT;
	physical = initrd_range[0];
	size = initrd_range[1];

	/* Uses whole blocks only; a tail shorter than a block holds no data of the image. */
	size -= size % VF2_BLOCK_SIZE;
	if (size == 0)
		return ENOENT;

	/*
	 * Finds the ramdisk in the direct map.  RAM is mapped in one piece,
	 * so the range is usable when both its ends are in managed RAM and
	 * their aliases are as far apart as the addresses.
	 */
	first = kern_pmem_to_kernel((hal_physaddr_t)physical);
	if (first == NULL)
		return EFAULT;
	last = kern_pmem_to_kernel((hal_physaddr_t)(physical + size - 1));
	if (last == NULL)
		return EFAULT;
	if ((uint64_t)(last - first) != size - 1)
		return EFAULT;

	/* Publishes the memory as the ramdisk's disk. */
	error = drv_ramdisk_create("ram0", first, size, &ramdisk);
	if (error != 0) {
		kern_logf("visionfive2: ramdisk unavailable (%d)\n", error);
		return error;
	}

	/* Reports the ramdisk's size and place. */
	kern_logf("visionfive2: ramdisk ram0 %llu KiB at %llx\n",
		  (unsigned long long)(size / 1024U),
		  (unsigned long long)physical);

	/* Succeeded: the ramdisk is a disk. */
	return 0;
}

/*
 * Reads the screen the hardware layer names under "riscv64.framebuffer"
 * and writes it to the boot log, refusing values that do not describe a
 * screen: a format other than the two four-byte ones, rows shorter than
 * the width, or memory too small for every row.
 */
static void
describe_framebuffer(
	void)
{
	struct kern_boot_framebuffer framebuffer;
	uint64_t needed;
	int error;

	/* Reads the named values; a boot without the loader's screen has none. */
	error = kern_boot_framebuffer("riscv64.framebuffer", &framebuffer);
	if (error != 0) {
		kern_logf("visionfive2: no framebuffer (%d)\n", error);
		return;
	}

	/* Refuses a pixel format the hardware layer does not name. */
	if (framebuffer.format != KERN_BOOT_FRAMEBUFFER_RGBX8888 &&
	    framebuffer.format != KERN_BOOT_FRAMEBUFFER_BGRX8888) {
		kern_logf("visionfive2: framebuffer of unknown format %u\n", framebuffer.format);
		return;
	}

	/* Refuses rows shorter than the width, the pitch being in bytes. */
	if ((uint64_t)framebuffer.pitch < (uint64_t)framebuffer.width * VF2_PIXEL_BYTES) {
		kern_logf("visionfive2: framebuffer pitch %u shorter than its width %u\n",
			  framebuffer.pitch,
			  framebuffer.width);
		return;
	}

	/* Refuses memory too small for every row. */
	needed = (uint64_t)framebuffer.pitch * framebuffer.height;
	if (framebuffer.size < needed) {
		kern_logf("visionfive2: framebuffer of %llu bytes for %llu\n",
			  (unsigned long long)framebuffer.size,
			  (unsigned long long)needed);
		return;
	}

	/* Succeeded: the screen as the hardware layer named it. */
	kern_logf("visionfive2: framebuffer %ux%u pitch %u format %u at %llx size %llx\n",
		  framebuffer.width,
		  framebuffer.height,
		  framebuffer.pitch,
		  framebuffer.format,
		  (unsigned long long)framebuffer.physical_base,
		  (unsigned long long)framebuffer.size);
}

/*
 * Finds the system control blocks, clock and reset generators and pin
 * controllers in the device tree, and logs the rates and the card detect
 * pin.
 *
 * A tree that cannot be read, or one without the blocks, leaves the board
 * without its devices' clocks; the boot goes on with the ramdisk.
 */
static void
probe_soc(
	void)
{
	const uint64_t *fdt_range;
	const uint64_t *ccache;
	struct drv_fdt fdt;
	const void *blob;
	int error;

	/* Says whether the hardware layer found the cache controller that cache maintenance writes. */
	ccache = hal_get_arch_handoff("riscv64.ccache.base");
	if (ccache != NULL) {
		kern_logf("visionfive2: ccache at 0x%llx, cache maintenance on\n", (unsigned long long)*ccache);
	} else {
		kern_logf("visionfive2: ccache unavailable, no cache maintenance\n");
	}

	/* Finds the device tree's range the hardware layer kept. */
	fdt_range = hal_get_arch_handoff("riscv64.fdt");
	if (fdt_range == NULL) {
		kern_logf("visionfive2: no device tree\n");
		return;
	}

	/* Finds the tree's bytes in the direct map, refusing a tree outside RAM. */
	blob = kern_pmem_to_kernel((hal_physaddr_t)fdt_range[0]);
	if (blob == NULL) {
		kern_logf("visionfive2: device tree outside RAM\n");
		return;
	}

	/* Refuses a tree whose header does not check out. */
	error = drv_fdt_open(&fdt, blob, (size_t)fdt_range[1]);
	if (error != 0) {
		kern_logf("visionfive2: unreadable device tree (%d)\n", error);
		return;
	}

	/* Maps the firmware console's UART, which needs nothing else of the SoC. */
	probe_console_uart(&fdt);

	/* Maps the system control blocks, which hold the PLL settings. */
	error = drv_vf2_syscon_init(&fdt);
	if (error == ENODEV) {
		/*
		 * A tree without the blocks is not in the binding of Linux's
		 * mainline device tree, which the board's drivers read: StarFive's
		 * U-Boot hands over its own tree when bootefi is given
		 * ${fdtcontroladdr}.  The EFI partition carries the mainline trees.
		 */
		kern_logf("visionfive2: system control blocks unavailable (%d)\n", error);
		kern_logf("visionfive2: the device tree is not Linux's mainline binding; boot with the EFI partition's "
			  "dtb/jh7110-starfive-visionfive-2-v1.3b.dtb (or -v1.2a.dtb) loaded to ${fdt_addr_r} and passed to bootefi\n");
		return;
	} else if (error != 0) {
		kern_logf("visionfive2: system control blocks unavailable (%d)\n", error);
		return;
	}

	/* Maps the clock and reset generators. */
	error = drv_vf2_crg_init(&fdt);
	if (error != 0) {
		kern_logf("visionfive2: clock generators unavailable (%d)\n", error);
		return;
	}

	/* Maps the pin controllers. */
	error = drv_vf2_pinctrl_init(&fdt);
	if (error != 0) {
		kern_logf("visionfive2: pin controllers unavailable (%d)\n", error);
		return;
	}

	/* Logs what the firmware left the clocks and the card slot at. */
	describe_clocks();
	describe_card_detect(&fdt);

	/* Keeps the tree for the devices brought up after the disk registry is reset. */
	soc_tree = fdt;
	soc_ready = 1;

	/* Readies the watchdog the reboot falls back on. */
	prepare_reset_watchdog(&fdt);

	/* Readies the PMIC's bus the firmware turns the power off through. */
	prepare_pmic_bus(&fdt);

	/* Starts the PCIe root complexes and the USB and NVMe drivers behind them. */
	error = drv_vf2_pcie_init(&fdt, VF2_DMA_DEFAULT_COHERENT);
	if (error != 0 && error != ENODEV)
		kern_logf("visionfive2: PCIe unavailable (%d)\n", error);

	/* Publishes the headphone jack; the board boots without sound when it fails. */
	error = drv_vf2_pwmdac_attach(&fdt, VF2_DMA_DEFAULT_COHERENT);
	if (error != 0 && error != ENODEV)
		kern_logf("visionfive2: sound unavailable (%d)\n", error);
#if CONFIG_DRIVER_VF2_GPU_VPU

	/* Brings the GPU core up as far as its identity; the board boots without it when it fails. */
	error = drv_vf2_gpu_attach(&fdt, &vf2_gpu_builtin);
	if (error != 0)
		kern_logf("visionfive2: GPU unavailable (%d)\n", error);

	/* Reads the display controller the loader left on and decides on its takeover. */
	probe_display_controller(&fdt);
#endif
#if CONFIG_DRIVER_VF2_GPU_VPU || CONFIG_DRIVER_VF2_VPU_PROBE

	/* Starts the video decoder's bring-up; the board boots without video when it fails. */
	error = drv_vf2_vpu_attach(&fdt, &vf2_vpu_builtin);
	if (error != 0)
		kern_logf("visionfive2: video decoder unavailable (%d)\n", error);
#endif
#ifdef CONFIG_VF2_DMA_TEST

	/* The test kernel's DMA coherency check. */
	error = drv_vf2_dmatest_publish(&soc_tree);
	if (error != 0)
		kern_logf("visionfive2: DMA test unavailable (%d)\n", error);
#endif
}

/*
 * Writes the PLLs' rates and the SD card clock's rate to the boot log.
 *
 * The rates are computed from the registers, for comparing with the
 * values the firmware's memory dump shows.  A rate that cannot be
 * computed is logged as its error.
 */
static void
describe_clocks(
	void)
{
	struct drv_vf2_clock clock;
	uint64_t pll_rates[3];
	uint64_t bus_rate;
	uint64_t card_rate;
	int pll_errors[3];
	int bus_error;
	int card_error;
	unsigned pll;

	/* Computes the three PLLs' rates. */
	for (pll = 0; pll < 3U; pll++) {
		pll_errors[pll] = drv_vf2_pll_get_rate(pll, &pll_rates[pll]);
		if (pll_errors[pll] != 0)
			pll_rates[pll] = 0;
	}

	/* Logs them, each with its error, zero when computed. */
	kern_logf("visionfive2: pll0 %llu Hz (%d), pll1 %llu Hz (%d), pll2 %llu Hz (%d)\n",
		  (unsigned long long)pll_rates[0],
		  pll_errors[0],
		  (unsigned long long)pll_rates[1],
		  pll_errors[1],
		  (unsigned long long)pll_rates[2],
		  pll_errors[2]);

	/* Computes the AXI configuration bus's rate, which the card clock divides. */
	clock.crg = DRV_VF2_CRG_SYS;
	clock.index = VF2_AXI_CONFIG_CLOCK;
	bus_error = drv_vf2_clock_get_rate(&clock, &bus_rate);
	if (bus_error != 0)
		bus_rate = 0;

	/* Computes the SD card clock's rate. */
	clock.index = VF2_SD_CARD_CLOCK;
	card_error = drv_vf2_clock_get_rate(&clock, &card_rate);
	if (card_error != 0)
		card_rate = 0;

	/* Logs both, each with its error, zero when computed. */
	kern_logf("visionfive2: axi_cfg0 %llu Hz (%d), sdcard %llu Hz (%d)\n",
		  (unsigned long long)bus_rate,
		  bus_error,
		  (unsigned long long)card_rate,
		  card_error);
}

/*
 * Writes whether a card is in the SD slot to the boot log.
 *
 * The slot's card detect pin is made an input and read once.
 */
static void
describe_card_detect(
	const struct drv_fdt *fdt)
{
	struct drv_vf2_gpio card_detect;
	uint64_t address;
	uint64_t size;
	uint32_t node;
	int present;
	int error;

	/* Finds the SD controller the slot is wired to among the controllers. */
	node = DRV_FDT_NO_NODE;
	for (;;) {
		/* Moves to the next controller; none left means no slot. */
		error = drv_fdt_find_compatible(fdt, "starfive,jh7110-mmc", node, &node);
		if (error != 0) {
			kern_logf("visionfive2: no SD card slot (%d)\n", error);
			return;
		}

		/* Stops at the controller whose registers are the slot's. */
		error = drv_fdt_reg(fdt, node, 0, &address, &size);
		if (error == 0 && address == VF2_SD_REGISTERS)
			break;
	}

	/* Finds the card detect pin. */
	error = drv_vf2_gpio_lookup(fdt, node, "cd-gpios", &card_detect);
	if (error != 0) {
		kern_logf("visionfive2: no card detect pin (%d)\n", error);
		return;
	}

	/* Makes the pin an input. */
	error = drv_vf2_gpio_configure_input(&card_detect);
	if (error != 0) {
		kern_logf("visionfive2: card detect pin unusable (%d)\n", error);
		return;
	}

	/* Reads whether a card is in. */
	error = drv_vf2_gpio_read(&card_detect, &present);
	if (error != 0) {
		kern_logf("visionfive2: card detect unreadable (%d)\n", error);
		return;
	}

	/* Succeeded: logs the slot's state. */
	if (present != 0) {
		kern_logf("visionfive2: SD card present (gpio %u)\n", card_detect.pin);
	} else {
		kern_logf("visionfive2: SD card absent (gpio %u)\n", card_detect.pin);
	}
}

/*
 * Brings up the SD card slot and publishes its card as mmcblk0.
 *
 * A board whose SoC blocks did not come up, an empty slot or a card that
 * fails leaves the board without the disk; the boot goes on.
 */
static void
attach_sd_card(
	void)
{
	int error;

	/* Needs the clocks, resets and pins the slot's glue switches. */
	if (!soc_ready) {
		kern_logf("visionfive2: SD card slot not brought up: SoC blocks unavailable\n");
		return;
	}

	/* Brings the slot and its card up. */
	error = drv_vf2_mmc_attach(&soc_tree, &sd_card);
	if (error != 0) {
		sd_card = NULL;
		kern_logf("visionfive2: no SD card disk (%d)\n", error);
		return;
	}

	/* Succeeded: the card is a disk. */
	kern_logf("visionfive2: SD card is %s\n", sd_card->d_name);
}

#if CONFIG_DRIVER_VF2_ETHERNET
/*
 * Brings up the two Ethernet ports and publishes them as en0 and en1.
 *
 * A board whose SoC blocks did not come up leaves the board without
 * either interface; a port that fails leaves it without that one.  The
 * boot goes on either way.
 */
static void
attach_ethernet(
	void)
{
	unsigned port;
	int error;

	/* Needs the clocks, resets and pins the ports' glue switches. */
	if (!soc_ready) {
		kern_logf("visionfive2: Ethernet not brought up: SoC blocks unavailable\n");
		return;
	}

	/* Brings each port and its PHY up, the second whatever became of the first. */
	for (port = 0; port < DRV_VF2_ETHERNET_PORTS; port++) {
		/* Brings the port up; a failure is logged and the next port is tried. */
		error = drv_vf2_ethernet_attach(&soc_tree, port, VF2_DMA_DEFAULT_COHERENT);
		if (error != 0) {
			kern_logf("visionfive2: no Ethernet en%u (%d)\n", port, error);
			continue;
		}

		/* The port is a network interface. */
		kern_logf("visionfive2: Ethernet is en%u\n", port);
	}
}
#endif

/*
 * Writes the SD card's partitions to the boot log: each one's number,
 * first block and size, its label when the table gives one, and whether
 * it is the EFI system partition.
 */
static void
describe_sd_partitions(
	void)
{
	const struct partition *entry;
	const char *label;
	const char *kind;
	int count;
	int index;

	/* A board without the card has nothing to list. */
	if (sd_card == NULL)
		return;

	/* Reads the card's partition table. */
	count = partition_scan(sd_card, sd_partitions, PARTITION_MAX);
	if (count < 0) {
		kern_logf("visionfive2: %s partition table unreadable (%d)\n", sd_card->d_name, count);
		return;
	}

	/* Writes how many partitions there are. */
	kern_logf("visionfive2: %s has %d partitions\n", sd_card->d_name, count);

	/* Writes each partition. */
	for (index = 0; index < count; index++) {
		/* Takes the partition's label, empty when the table gives none. */
		entry = &sd_partitions[index];
		label = "";
		if ((entry->p_flags & PARTITION_HAS_LABEL) != 0)
			label = entry->p_label;

		/* Marks the EFI system partition. */
		kind = "";
		if ((entry->p_flags & PARTITION_EFI_SYSTEM) != 0)
			kind = ", EFI system";

		/* Writes the partition's line. */
		kern_logf("visionfive2: %s partition %u start %llu blocks %llu (%llu MiB) \"%s\"%s\n",
			  sd_card->d_name,
			  entry->p_index + 1U,
			  (unsigned long long)entry->p_start_block,
			  (unsigned long long)entry->p_block_count,
			  (unsigned long long)(entry->p_block_count / 2048ULL),
			  label,
			  kind);
	}
}
#if CONFIG_DRIVER_VF2_GPU_VPU

/*
 * Reads the display controller the loader left on, from the tree's
 * enabled node when there is one and the board's description otherwise,
 * and has the display driver decide whether its screen can be taken over.
 *
 * The controller is read only when its power domain is on; reading a
 * powered-down block would stop the bus.
 */
static void
probe_display_controller(
	const struct drv_fdt *fdt)
{
	struct drv_powervr_dc_place place;
	const uint8_t *cells;
	uint32_t length;
	uint32_t node;
	struct kern_boot_framebuffer framebuffer;
	bool enabled;
	int powered;
	int error;

	/* Starts from the board's own description of the controller. */
	place = vf2_dc_builtin;

	/* Takes the windows and the interrupt from a node the tree enables, when there is one. */
	error = drv_fdt_find_compatible(fdt, "starfive,jh7110-dc8200", DRV_FDT_NO_NODE, &node);
	enabled = false;
	if (error == 0)
		enabled = drv_fdt_node_enabled(fdt, node);
	if (enabled) {
		error = drv_fdt_reg(fdt, node, 0, &place.control, &place.control_size);
		if (error == 0)
			error = drv_fdt_reg(fdt, node, 1, &place.display, &place.display_size);
		if (error != 0) {
			kern_logf("dc8200: no-go (unreadable device tree node, %d)\n", error);
			return;
		}

		error = drv_fdt_property(fdt, node, "interrupts", &cells, &length);
		if (error == 0 && length >= 4U)
			place.interrupt = (uint32_t)drv_fdt_cells_value(cells, 0, 1U);
	}

	/* Lights the output itself when the loader left no screen or the boot line names a mode. */
	if (drv_powervr_dc_own_wanted()) {
		light_display(&place);
		return;
	}

	/* Leaves the controller alone when its power domain is off or unknown. */
	error = drv_vf2_pmu_powered(DRV_VF2_PD_VOUT, &powered);
	if (error != 0) {
		kern_logf("dc8200: no-go (power domain unknown, %d)\n", error);
		return;
	}

	/*
	 * An off domain under a loader's screen means the loader tore the
	 * output down when the kernel took the machine: StarFive's U-Boot
	 * removes its DC8200 video device on ExitBootServices, clearing the
	 * planes, stopping the clocks and turning PD_VOUT off, so the handed
	 * framebuffer is no longer shown.
	 *
	 * Procedure referenced:
	 * StarFive U-Boot JH7110_VisionFive2_devel drivers/video/starfive/
	 * sf_vop.c (DM_FLAG_OS_PREPARE, the remove hook ending in the VOUT
	 * domain's power-off) and lib/efi_loader/efi_boottime.c
	 * (dm_remove_devices_flags(DM_REMOVE_ACTIVE_ALL) on exit).
	 */
	if (!powered) {
		if (kern_boot_framebuffer("riscv64.framebuffer", &framebuffer) == 0) {
			kern_logf("dc8200: no-go (power domain off, loader removed its output at exit)\n");
			light_display(&place);
			return;
		}
		kern_logf("dc8200: no-go (power domain off)\n");
		return;
	}

	/*
	 * Leaves the controller alone when a clock its registers need is
	 * stopped; a loader's screen whose clocks were stopped is lit again
	 * by the board.
	 */
	error = check_display_clocks();
	if (error != 0) {
		if (kern_boot_framebuffer("riscv64.framebuffer", &framebuffer) == 0)
			light_display(&place);
		return;
	}

	/* Has the display driver read the controller and log its decision. */
	error = drv_powervr_dc_probe(&place);
	if (error != 0 && error != ENOENT) {
		kern_logf("visionfive2: display controller unread (%d)\n", error);
		return;
	}

	/* Lets a fatal stop take the screen back once the controller is read. */
	if (error == 0)
		vf2_fatal_display = drv_powervr_dc_restore_fatal;
}

/*
 * Has the display driver light the HDMI output at its own mode.
 *
 * When the loader left a screen, the output is already powered and
 * clocked and is only set to the mode; otherwise the board powers it up
 * first.  Either way the plane becomes the screen a fatal stop returns to.
 */
static void
light_display(
	const struct drv_powervr_dc_place *place)
{
	struct drv_powervr_dc_own_place own;
	struct kern_boot_framebuffer framebuffer;
	int loader_screen;
	int powered;
	int error;

	own.controller = *place;
	own.hdmi = VF2_HDMI_BASE;
	own.hdmi_size = VF2_HDMI_SIZE;
	own.subsystem = 0;
	own.subsystem_size = 0;

	/*
	 * Finds whether the loader's output is still lit: a framebuffer was
	 * handed, the power domain is on and the registers' clocks run.  A
	 * loader that tore its output down at exit leaves the framebuffer's
	 * memory, which the driver shows again after powering the output.
	 */
	error = kern_boot_framebuffer("riscv64.framebuffer", &framebuffer);
	loader_screen = 0;
	if (error == 0)
		loader_screen = 1;
	if (loader_screen) {
		error = drv_vf2_pmu_powered(DRV_VF2_PD_VOUT, &powered);
		if (error != 0 || !powered)
			loader_screen = 0;
	}
	if (loader_screen) {
		error = check_display_clocks();
		if (error != 0)
			loader_screen = 0;
	}

	/* An unlit one is powered, clocked and released from reset first. */
	if (!loader_screen) {
		error = power_display();
		if (error != 0)
			return;
		own.subsystem = VF2_DSS_BASE;
		own.subsystem_size = VF2_DSS_SIZE;
	}

	/* Has the display driver set the mode and show its framebuffer. */
	error = drv_powervr_dc_own_mode(&own);
	if (error == ENODEV)
		describe_display_power();
	if (error != 0) {
		kern_logf("visionfive2: display not lit (%d)\n", error);
		return;
	}

	/* Lets a fatal stop take the screen back to the driver's framebuffer. */
	vf2_fatal_display = drv_powervr_dc_restore_fatal;
}

/*
 * Starts, in table order, the display gates of one clock generator.
 */
static int
start_display_gates(
	enum drv_vf2_crg crg)
{
	const struct vf2_dc_gate *gate;
	unsigned index;
	int error;

	/* Starts each of the generator's gates in order. */
	for (index = 0; index < sizeof(vf2_dc_start_gates) / sizeof(vf2_dc_start_gates[0]); index++) {
		gate = &vf2_dc_start_gates[index];
		if (gate->clock.crg != crg)
			continue;
		error = drv_vf2_clock_enable(&gate->clock);
		if (error != 0) {
			kern_logf("dc8200: own mode: clock %s not started (%d)\n", gate->name, error);
			return error;
		}
	}

	/* Succeeded: every gate of the generator is open. */
	return 0;
}

/*
 * Releases, in table order, the display reset lines of one clock
 * generator.
 */
static int
release_display_resets(
	enum drv_vf2_crg crg)
{
	const struct drv_vf2_reset *reset;
	unsigned index;
	int error;

	/* Releases each of the generator's lines in order. */
	for (index = 0; index < sizeof(vf2_dc_start_resets) / sizeof(vf2_dc_start_resets[0]); index++) {
		reset = &vf2_dc_start_resets[index];
		if (reset->crg != crg)
			continue;
		error = drv_vf2_reset_deassert(reset);
		if (error != 0) {
			kern_logf("dc8200: own mode: reset %u/%u not released (%d)\n",
				  (unsigned)reset->crg,
				  reset->index,
				  error);
			return error;
		}
	}

	/* Succeeded: every line of the generator is released. */
	return 0;
}

/*
 * Logs, on one line, each display gate's and reset line's state, after the
 * controller read back an unknown model: '+' open or released, '-' stopped
 * or held, '?' unreadable.
 */
static void
describe_display_power(
	void)
{
	char line[256];
	size_t used;
	unsigned index;
	int state;
	int error;
	char mark;

	used = 0;
	line[0] = '\0';

	/* Lists each gate. */
	for (index = 0; index < sizeof(vf2_dc_start_gates) / sizeof(vf2_dc_start_gates[0]); index++) {
		error = drv_vf2_clock_running(&vf2_dc_start_gates[index].clock, &state);
		mark = error != 0 ? '?' : (state ? '+' : '-');
		used += (size_t)kern_snprintf(line + used, sizeof(line) - used, " %s%c",
					 vf2_dc_start_gates[index].name, mark);
		if (used >= sizeof(line))
			break;
	}

	/* Lists each reset line. */
	for (index = 0; index < sizeof(vf2_dc_start_resets) / sizeof(vf2_dc_start_resets[0]) && used < sizeof(line); index++) {
		error = drv_vf2_reset_released(&vf2_dc_start_resets[index], &state);
		mark = error != 0 ? '?' : (state ? '+' : '-');
		used += (size_t)kern_snprintf(line + used, sizeof(line) - used, " rst%u/%u%c",
					 (unsigned)vf2_dc_start_resets[index].crg,
					 vf2_dc_start_resets[index].index, mark);
	}

	kern_logf("dc8200: display power:%s\n", line);
}

/*
 * Powers the display output up: its power domain, its clocks, the LCD
 * clock's source and its reset lines.
 *
 * The HDMI panel's pixel clock runs from the HDMI PHY's output (the VOUT
 * generator's hdmitx0_pixelclk input), as for display 0 in the vendor
 * driver; the PHY drives it once the HDMI PLL locks.
 *
 * Procedure referenced:
 * StarFive Linux JH7110_VisionFive2_6.12.y_devel 4cecf169f38e
 * drivers/gpu/drm/verisilicon/vs_dc.c (dc_init and vs_dc_enable: the
 * clocks enabled, the controller's resets released, the LCD clock on
 * display 0's pixel clock, display 0's pixel clock on hdmitx0_pixelclk)
 * and inno_hdmi.c
 * (inno_hdmi_enable_clk_deassert_rst).
 */
static int
power_display(
	void)
{
	struct drv_vf2_clock lcd;
	struct drv_vf2_clock pixel;
	int powered;
	int error;

	/* Turns the display's power domain on when it is off. */
	error = drv_vf2_pmu_powered(DRV_VF2_PD_VOUT, &powered);
	if (error != 0) {
		kern_logf("dc8200: own mode: power domain unknown (%d)\n", error);
		return error;
	}

	if (!powered) {
		error = drv_vf2_pmu_set_power(DRV_VF2_PD_VOUT, 1);
		if (error != 0) {
			kern_logf("dc8200: own mode: power domain not on (%d)\n", error);
			return error;
		}
	}

	/*
	 * Starts the SYS generator's display gates, then releases its display
	 * resets: SYSRST_VOUT_TOP_SRC holds the VOUT generator itself in
	 * reset, so its gates are opened only after that line is released, as
	 * in the vendor's U-Boot (sf_vop.c vout_probe_resources_jh7110).
	 */
	error = start_display_gates(DRV_VF2_CRG_SYS);
	if (error != 0)
		return error;
	error = release_display_resets(DRV_VF2_CRG_SYS);
	if (error != 0)
		return error;

	/* Starts the VOUT generator's gates once it is out of reset. */
	error = start_display_gates(DRV_VF2_CRG_VOUT);
	if (error != 0)
		return error;

	/* Runs the LCD clock from the HDMI panel's pixel clock. */
	lcd.crg = DRV_VF2_CRG_VOUT;
	lcd.index = 9U;
	pixel.crg = DRV_VF2_CRG_VOUT;
	pixel.index = 7U;
	error = drv_vf2_clock_set_parent(&lcd, &pixel);
	if (error != 0) {
		kern_logf("dc8200: own mode: LCD clock source not set (%d)\n", error);
		return error;
	}

	/* Runs the HDMI panel's pixel clock from the HDMI PHY's output. */
	error = drv_vf2_clock_set_input_parent(&pixel, "hdmitx0_pixelclk");
	if (error != 0) {
		kern_logf("dc8200: own mode: pixel clock source not set (%d)\n", error);
		return error;
	}

	/* Releases the VOUT generator's controller and HDMI lines. */
	error = release_display_resets(DRV_VF2_CRG_VOUT);
	if (error != 0)
		return error;

	/* Succeeded: the output is powered, clocked and out of reset. */
	return 0;
}

/*
 * Checks that every clock the display controller's registers need is
 * running, logging the first stopped one as the no-go reason.
 *
 * The SYS gates are read first, since the VOUT generator's own registers
 * are behind them.  A tree without the VOUT generator leaves its gates
 * unchecked, as before the generator was known.  EBUSY means a clock is
 * stopped; another error that a gate could not be read.
 */
static int
check_display_clocks(
	void)
{
	const struct vf2_dc_gate *gate;
	unsigned index;
	int running;
	int error;

	/* Reads each gate in bus order. */
	for (index = 0; index < sizeof(vf2_dc_gates) / sizeof(vf2_dc_gates[0]); index++) {
		/* Reads the gate's state. */
		gate = &vf2_dc_gates[index];
		error = drv_vf2_clock_running(&gate->clock, &running);

		/* Skips the VOUT generator's gates when the tree does not describe it. */
		if (error == ENODEV && gate->clock.crg == DRV_VF2_CRG_VOUT)
			continue;

		/* Refuses a gate that cannot be read. */
		if (error != 0) {
			kern_logf("dc8200: no-go (clock %s unknown, %d)\n", gate->name, error);
			return error;
		}

		/* Refuses a stopped gate: the controller's registers would not answer. */
		if (!running) {
			kern_logf("dc8200: no-go (clock %s stopped)\n", gate->name);
			return EBUSY;
		}
	}

	/* Succeeded: every gate the registers need is open. */
	return 0;
}
#endif

/*
 * Puts the display controller's plane back on the loader's screen for a
 * fatal stop, before the console draws its text there.  The console calls
 * it only while it has not left the screen.  Runs with interrupts
 * disabled.
 */
static void
reveal_fatal(
	void)
{
#if CONFIG_DRIVER_VF2_GPU_VPU
	/* Takes the screen back when the display driver read the controller. */
	if (vf2_fatal_display != NULL)
		vf2_fatal_display();
#endif
}

/*
 * Maps the UART /chosen/stdout-path names; kern_platform_input_init()
 * starts its input.  A tree without one leaves the console on the screen
 * alone.
 */
static void
probe_console_uart(
	const struct drv_fdt *fdt)
{
	int error;

	/* Finds and maps the firmware console's UART. */
	error = drv_ns16550_probe_console(fdt, &console_uart);
	if (error != 0) {
		kern_logf("visionfive2: no console UART (%d)\n", error);
		return;
	}

	/* Keeps it for the console's output and input. */
	console_uart_present = 1;
	kern_logf("visionfive2: console UART at %llx\n", (unsigned long long)console_uart.physical);
}

/*
 * Writes one character of the console to its UART, ending each line with
 * a carriage return as the firmware's console did.  Never sleeps.
 */
static void
console_uart_putc(
	int character)
{
	/* A new line returns the carriage first. */
	if (character == '\n')
		drv_ns16550_putc_polled(&console_uart, (uint8_t)'\r');

	/* The character itself. */
	drv_ns16550_putc_polled(&console_uart, (uint8_t)character);
}

/*
 * Publishes the console: the loader's screen, the UART, the text console
 * over both, and the screen's /dev/graphics backend.
 */
static void
start_console(
	void)
{
	struct kern_boot_framebuffer screen;
	int error;

	/* Gives the console the UART, when the tree named one. */
	if (console_uart_present)
		vf2_console_board.serial_write = console_uart_putc;

	/* Lets a fatal stop take the display back to the loader's screen. */
	vf2_console_board.reveal_fatal = reveal_fatal;

	/* Maps the loader's screen; without one the console is the UART alone. */
	error = kern_boot_framebuffer("riscv64.framebuffer", &screen);
	if (error == 0 && screen.size != 0U) {
		error = drv_boot_fb_init(&screen, 0U);
		if (error != 0)
			kern_logf("visionfive2: framebuffer not mapped (%d)\n", error);
	}

	/* Starts the text console over the screen and the UART. */
	drv_fb_text_init(&vf2_console_board);

	/* Offers the screen to /dev/graphics; without one there is no device. */
	error = drv_boot_fb_register_backend();
	if (error != 0 && error != ENODEV)
		kern_logf("graphics: loader framebuffer not offered (%d)\n", error);
}

/*
 * Brings the watchdog up as far as the reboot needs it: its bus and
 * counter clocks on, its two resets released and its registers mapped,
 * the counter left stopped.  A tree without it, or a step that fails,
 * leaves reset_watchdog NULL and is logged.
 */
static void
prepare_reset_watchdog(
	const struct drv_fdt *fdt)
{
	struct drv_vf2_clock clock;
	struct drv_vf2_reset reset;
	static const char *const clock_names[2] = { "apb", "core" };
	uint64_t address;
	uint64_t size;
	uint32_t node;
	unsigned position;
	void *mapped;
	int error;

	/* Finds the watchdog's node; a tree without one leaves the firmware alone to reboot. */
	error = drv_fdt_find_compatible(fdt, "starfive,jh7110-wdt", DRV_FDT_NO_NODE, &node);
	if (error != 0)
		return;

	/* Reads where its registers are. */
	error = drv_fdt_reg(fdt, node, 0, &address, &size);
	if (error != 0) {
		kern_logf("visionfive2: watchdog registers not found (%d)\n", error);
		return;
	}

	/* Refuses a block too small for the lock register. */
	if (size < VF2_WDT_BLOCK_SIZE) {
		kern_logf("visionfive2: watchdog registers too small (%llu bytes)\n", (unsigned long long)size);
		return;
	}

	/* Starts its bus and counter clocks and releases its two resets, in the tree's order. */
	for (position = 0; position < 2U; position++) {
		/* Finds the clock the name selects. */
		error = drv_vf2_clock_lookup(fdt, node, clock_names[position], &clock);
		if (error != 0) {
			kern_logf("visionfive2: watchdog clock %s not found (%d)\n", clock_names[position], error);
			return;
		}

		/* Starts it. */
		error = drv_vf2_clock_enable(&clock);
		if (error != 0) {
			kern_logf("visionfive2: watchdog clock %s not started (%d)\n", clock_names[position], error);
			return;
		}

		/* Finds the reset at the same position. */
		error = drv_vf2_reset_lookup_index(fdt, node, position, &reset);
		if (error != 0) {
			kern_logf("visionfive2: watchdog reset %u not found (%d)\n", position, error);
			return;
		}

		/* Releases it. */
		error = drv_vf2_reset_deassert(&reset);
		if (error != 0) {
			kern_logf("visionfive2: watchdog reset %u not released (%d)\n", position, error);
			return;
		}
	}

	/* Maps the registers as device memory. */
	error = kern_device_map(address, VF2_WDT_BLOCK_SIZE, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0) {
		kern_logf("visionfive2: watchdog not mapped (%d)\n", error);
		return;
	}

	/* Succeeded: the reboot can arm the watchdog. */
	reset_watchdog = mapped;
}

/*
 * Waits a few milliseconds by the clock counter, so that the console UART's
 * FIFO sends what the panic report wrote last.  Without a counter it does
 * not wait.
 */
static void
drain_console_uart(
	void)
{
	uint64_t start;
	uint64_t now;
	uint64_t frequency;
	uint64_t needed;

	/* Without a counter there is nothing to time the wait with. */
	start = 0U;
	frequency = 0U;
	if (!kern_rtc_read_counter(&start, &frequency) || frequency == 0U)
		return;

	/* Waits for VF2_PANIC_DRAIN_MS, and gives up if the counter stops answering. */
	needed = frequency * VF2_PANIC_DRAIN_MS / 1000U;
	for (;;) {
		now = 0U;
		if (!kern_rtc_read_counter(&now, &frequency) || frequency == 0U)
			return;
		if (now - start >= needed)
			return;
		hal_compiler_barrier();
	}
}

/*
 * Starts the watchdog so that its expiry resets the SoC about two
 * seconds later, unless the firmware's reset comes first.
 */
static void
arm_reset_watchdog(
	void)
{
	/* A board whose watchdog did not come up reboots through the firmware alone. */
	if (reset_watchdog == NULL)
		return;

	/* Unlocks the registers and stops the counter while it is set. */
	kern_mmio_write32((volatile uint32_t *)(reset_watchdog + VF2_WDT_LOCK), VF2_WDT_UNLOCK_KEY);
	kern_mmio_write32((volatile uint32_t *)(reset_watchdog + VF2_WDT_CONTROL), 0U);

	/* Clears a pending expiry and loads one second's count. */
	kern_mmio_write32((volatile uint32_t *)(reset_watchdog + VF2_WDT_CLEAR), 1U);
	kern_mmio_write32((volatile uint32_t *)(reset_watchdog + VF2_WDT_LOAD), VF2_WDT_COUNT);

	/* Starts the counter with the reset on expiry, then locks the registers again. */
	kern_mmio_write32((volatile uint32_t *)(reset_watchdog + VF2_WDT_CONTROL), VF2_WDT_ENABLE | VF2_WDT_RESET_ENABLE);
	kern_mmio_write32((volatile uint32_t *)(reset_watchdog + VF2_WDT_LOCK), ~VF2_WDT_UNLOCK_KEY);
}

/*
 * Brings the PMIC's I2C controller up for the firmware's power-off: its
 * pins, its clock and its reset as the tree names them, its registers
 * mapped, and the controller set up as a standard mode master.  The PMIC
 * is then read once, to show in the log that it answers.  A tree without
 * the PMIC, or a step that fails, leaves pmic_bus.registers NULL and is
 * logged.
 */
static void
prepare_pmic_bus(
	const struct drv_fdt *fdt)
{
	struct drv_vf2_clock clock;
	struct drv_vf2_reset reset;
	uint64_t address;
	uint64_t size;
	uint64_t rate;
	uint64_t high;
	uint64_t low;
	uint64_t hold;
	uint32_t pmic;
	uint32_t bus;
	uint32_t pmic_address;
	uint32_t sda_fall_ns;
	uint32_t scl_fall_ns;
	uint32_t hold_ns;
	uint32_t value;
	unsigned changed;
	void *mapped;
	int error;

	/* Finds the PMIC; a tree without one leaves the power-off to stop the harts. */
	error = drv_fdt_find_compatible(fdt, "x-powers,axp15060", DRV_FDT_NO_NODE, &pmic);
	if (error != 0)
		return;

	/* Reads its 7-bit address on the bus, a single cell. */
	pmic_address = drv_fdt_node_cells(fdt, pmic, "reg", VF2_I2C_ADDRESS_MAX + 1U);
	if (pmic_address > VF2_I2C_ADDRESS_MAX) {
		kern_logf("visionfive2: PMIC address not found\n");
		return;
	}

	/* Finds the bus it sits on, which the tree must enable. */
	error = drv_fdt_parent(fdt, pmic, &bus);
	if (error != 0) {
		kern_logf("visionfive2: PMIC bus not found (%d)\n", error);
		return;
	}
	if (!drv_fdt_node_enabled(fdt, bus)) {
		kern_logf("visionfive2: PMIC bus disabled in the device tree\n");
		return;
	}

	/* Reads where the controller's registers are, refusing a block too small for them. */
	error = drv_fdt_reg(fdt, bus, 0, &address, &size);
	if (error != 0) {
		kern_logf("visionfive2: PMIC bus registers not found (%d)\n", error);
		return;
	}
	if (size < VF2_I2C_BLOCK_SIZE) {
		kern_logf("visionfive2: PMIC bus registers too small (%llu bytes)\n", (unsigned long long)size);
		return;
	}

	/* Puts the bus's two lines on the controller; a tree that names no pins keeps the firmware's. */
	changed = 0;
	error = drv_vf2_pinctrl_apply_default(fdt, bus, &changed);
	if (error != 0 && error != ENOENT) {
		kern_logf("visionfive2: PMIC bus pins not set (%d)\n", error);
		return;
	}

	/* Finds the controller's clock, which also runs its SCL counts. */
	error = drv_vf2_clock_lookup(fdt, bus, "ref", &clock);
	if (error != 0) {
		kern_logf("visionfive2: PMIC bus clock not found (%d)\n", error);
		return;
	}

	/* Starts it. */
	error = drv_vf2_clock_enable(&clock);
	if (error != 0) {
		kern_logf("visionfive2: PMIC bus clock not started (%d)\n", error);
		return;
	}

	/* Reads its rate, which the counts are worked out from. */
	error = drv_vf2_clock_get_rate(&clock, &rate);
	if (error != 0 || rate == 0) {
		kern_logf("visionfive2: PMIC bus clock rate unknown (%d)\n", error);
		return;
	}

	/* Finds the controller's reset. */
	error = drv_vf2_reset_lookup_index(fdt, bus, 0, &reset);
	if (error != 0) {
		kern_logf("visionfive2: PMIC bus reset not found (%d)\n", error);
		return;
	}

	/* Releases it; U-Boot asserted it when it handed over. */
	error = drv_vf2_reset_deassert(&reset);
	if (error != 0) {
		kern_logf("visionfive2: PMIC bus reset not released (%d)\n", error);
		return;
	}

	/* Reads the lines' fall times and the data hold time the board's tree gives. */
	sda_fall_ns = drv_fdt_node_cells(fdt, bus, "i2c-sda-falling-time-ns", VF2_I2C_DEFAULT_FALL_NS);
	scl_fall_ns = drv_fdt_node_cells(fdt, bus, "i2c-scl-falling-time-ns", VF2_I2C_DEFAULT_FALL_NS);
	hold_ns = drv_fdt_node_cells(fdt, bus, "i2c-sda-hold-time-ns", 0U);

	/* Converts the high time, with the data line's fall, to clock cycles, rounded to the nearest. */
	high = (rate * ((uint64_t)VF2_I2C_SS_HIGH_NS + sda_fall_ns) + VF2_NS_PER_SECOND / 2U) / VF2_NS_PER_SECOND;

	/* Converts the low time, with the clock line's fall, the same way. */
	low = (rate * ((uint64_t)VF2_I2C_SS_LOW_NS + scl_fall_ns) + VF2_NS_PER_SECOND / 2U) / VF2_NS_PER_SECOND;

	/* Converts the data hold time the same way; 0 keeps the controller's own. */
	hold = (rate * (uint64_t)hold_ns + VF2_NS_PER_SECOND / 2U) / VF2_NS_PER_SECOND;

	/* Refuses counts the registers cannot hold, which a wrong rate would give. */
	if (high <= VF2_I2C_HCNT_LESS || high > VF2_I2C_COUNT_MAX + VF2_I2C_HCNT_LESS) {
		kern_logf("visionfive2: PMIC bus high count out of range at %llu Hz\n", (unsigned long long)rate);
		return;
	}
	if (low <= VF2_I2C_LCNT_LESS || low > VF2_I2C_COUNT_MAX + VF2_I2C_LCNT_LESS) {
		kern_logf("visionfive2: PMIC bus low count out of range at %llu Hz\n", (unsigned long long)rate);
		return;
	}
	if (hold > VF2_I2C_COUNT_MAX) {
		kern_logf("visionfive2: PMIC bus hold count out of range at %llu Hz\n", (unsigned long long)rate);
		return;
	}

	/* Maps the registers as device memory. */
	error = kern_device_map(address, VF2_I2C_BLOCK_SIZE, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0) {
		kern_logf("visionfive2: PMIC bus not mapped (%d)\n", error);
		return;
	}

	/* Records the bus for the setup below and the power-off. */
	pmic_bus.registers = mapped;
	pmic_bus.pmic_address = pmic_address;
	pmic_bus.high_count = (uint32_t)(high - VF2_I2C_HCNT_LESS);
	pmic_bus.low_count = (uint32_t)(low - VF2_I2C_LCNT_LESS);
	pmic_bus.hold_count = (uint32_t)hold;

	/* Sets the controller up. */
	error = configure_pmic_bus();
	if (error != 0) {
		kern_logf("visionfive2: PMIC bus at %llx not set up (%d)\n", (unsigned long long)address, error);
		pmic_bus.registers = NULL;
		(void)kern_device_unmap(mapped, VF2_I2C_BLOCK_SIZE);
		return;
	}

	/* Reads the register the firmware's power-off writes, to show the PMIC answers. */
	error = read_pmic(VF2_PMIC_POWER_REGISTER, &value);
	if (error != 0) {
		kern_logf("visionfive2: PMIC at %llx address %02x does not answer (%d)\n",
			  (unsigned long long)address, (unsigned)pmic_address, error);
		pmic_bus.registers = NULL;
		(void)kern_device_unmap(mapped, VF2_I2C_BLOCK_SIZE);
		return;
	}

	/* Succeeded: the power-off can go through the firmware. */
	kern_logf("visionfive2: PMIC at %llx address %02x, bus clock %llu Hz, SCL counts %u/%u, hold %u, "
		  "%u pin fields set, power register %02x\n",
		  (unsigned long long)address, (unsigned)pmic_address, (unsigned long long)rate,
		  (unsigned)pmic_bus.high_count, (unsigned)pmic_bus.low_count, (unsigned)pmic_bus.hold_count,
		  changed, (unsigned)value);
}

/*
 * Sets the PMIC's controller up as a standard mode master with its
 * interrupts masked, and leaves it disabled: a transfer, the firmware's
 * included, names the PMIC and enables it.
 *
 * Returns 0, ENODEV when the controller does not read as a DesignWare I2C
 * core, or ETIMEDOUT when it does not stop.
 */
static int
configure_pmic_bus(
	void)
{
	volatile uint8_t *registers;
	uint32_t value;
	int error;

	/* Refuses a controller that does not read back as the core: unclocked or held in reset. */
	registers = pmic_bus.registers;
	value = kern_mmio_read32((volatile uint32_t *)(registers + VF2_I2C_COMP_TYPE));
	if (value != VF2_I2C_COMP_TYPE_VALUE)
		return ENODEV;

	/* Stops it, since its mode and counts are written only while it is off. */
	error = stop_pmic_bus();
	if (error != 0)
		return error;

	/* Makes it a master of the standard mode, with 7-bit addresses and repeated starts. */
	value = VF2_I2C_CON_MASTER | VF2_I2C_CON_SPEED_STANDARD | VF2_I2C_CON_RESTART_ENABLE | VF2_I2C_CON_SLAVE_DISABLE;
	kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_CON), value);

	/* Sets the SCL high and low counts. */
	kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_SS_SCL_HCNT), pmic_bus.high_count);
	kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_SS_SCL_LCNT), pmic_bus.low_count);

	/* Sets the data hold the tree gives, keeping the receive hold. */
	if (pmic_bus.hold_count != 0) {
		value = kern_mmio_read32((volatile uint32_t *)(registers + VF2_I2C_SDA_HOLD));
		value = (value & VF2_I2C_SDA_HOLD_RX_MASK) | pmic_bus.hold_count;
		kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_SDA_HOLD), value);
	}

	/* Masks every interrupt: the transfers poll. */
	kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_INTR_MASK), 0U);

	/* Clears what earlier transfers left raised. */
	(void)kern_mmio_read32((volatile uint32_t *)(registers + VF2_I2C_CLR_INTR));

	/* Succeeded: the controller is set up and off. */
	return 0;
}

/*
 * Reads one register of the PMIC: the register number written, then one
 * byte read with a stop, polled.  The controller is left disabled.
 *
 * Returns 0, EIO when the PMIC did not acknowledge, or ETIMEDOUT when a
 * step did not finish.
 */
static int
read_pmic(
	uint32_t pmic_register,
	uint32_t *value)
{
	volatile uint8_t *registers;
	uint32_t raised;
	uint32_t abort_source;
	int error;

	/* Stops the controller while the PMIC's address is set. */
	registers = pmic_bus.registers;
	error = stop_pmic_bus();
	if (error != 0)
		return error;

	/* Names the PMIC and clears what earlier transfers left raised. */
	kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_TAR), pmic_bus.pmic_address);
	(void)kern_mmio_read32((volatile uint32_t *)(registers + VF2_I2C_CLR_INTR));

	/* Starts the controller. */
	kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_ENABLE), 1U);

	/* Writes the register number, then asks for one byte with a stop after it. */
	kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_DATA_CMD), pmic_register);
	kern_mmio_write32((volatile uint32_t *)(registers + VF2_I2C_DATA_CMD), VF2_I2C_DATA_CMD_READ | VF2_I2C_DATA_CMD_STOP);

	/* Waits for the byte. */
	error = wait_pmic_bus(VF2_I2C_STATUS, VF2_I2C_STATUS_RX_NOT_EMPTY, VF2_I2C_STATUS_RX_NOT_EMPTY);
	if (error != 0) {
		/* Tells an unacknowledged transfer from a stalled one. */
		raised = kern_mmio_read32((volatile uint32_t *)(registers + VF2_I2C_RAW_INTR_STAT));
		abort_source = kern_mmio_read32((volatile uint32_t *)(registers + VF2_I2C_TX_ABRT_SOURCE));
		(void)kern_mmio_read32((volatile uint32_t *)(registers + VF2_I2C_CLR_INTR));
		(void)stop_pmic_bus();
		if ((raised & VF2_I2C_INTR_TX_ABORT) != 0) {
			kern_logf("visionfive2: PMIC transfer aborted (source %08x)\n", (unsigned)abort_source);
			return EIO;
		}
		return error;
	}

	/* Takes the byte. */
	*value = kern_mmio_read32((volatile uint32_t *)(registers + VF2_I2C_DATA_CMD)) & 0xffU;

	/* Stops the controller again, as the firmware expects to find it. */
	return stop_pmic_bus();
}

/*
 * Disables the PMIC's controller and waits until it says it is off.
 *
 * Returns 0 or ETIMEDOUT.
 */
static int
stop_pmic_bus(
	void)
{
	/* Asks it to stop. */
	kern_mmio_write32((volatile uint32_t *)(pmic_bus.registers + VF2_I2C_ENABLE), 0U);

	/* Waits for its status to follow. */
	return wait_pmic_bus(VF2_I2C_ENABLE_STATUS, 1U, 0U);
}

/*
 * Waits, spinning on the counter, until the masked bits of one of the
 * PMIC controller's registers read as wanted.
 *
 * Returns 0, or ETIMEDOUT after VF2_I2C_STEP_US or when there is no
 * counter to time the wait by.
 */
static int
wait_pmic_bus(
	uint32_t offset,
	uint32_t mask,
	uint32_t wanted)
{
	uint64_t frequency;
	uint64_t start;
	uint64_t now;
	uint64_t limit;
	uint32_t value;
	bool counted;

	/* Notes when the wait started, and how many counts it may last. */
	counted = hal_rtc_read_counter(&start, &frequency);
	if (!counted)
		return ETIMEDOUT;
	limit = frequency * VF2_I2C_STEP_US / 1000000U;

	/* Reads the register until it matches or the time runs out. */
	for (;;) {
		/* Succeeded: the bits read as wanted. */
		value = kern_mmio_read32((volatile uint32_t *)(pmic_bus.registers + offset));
		if ((value & mask) == wanted)
			return 0;

		/* Gives up once the step's time has passed. */
		counted = hal_rtc_read_counter(&now, &frequency);
		if (!counted)
			return ETIMEDOUT;
		if (now - start > limit)
			return ETIMEDOUT;
	}
}

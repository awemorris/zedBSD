/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private MMIO implementation.
 *
 * Powers the device up and down, takes ownership of it, reads its station
 * address and publishes the boot context and the image loader.
 */

#include "intel-wifi-mmio.h"
#include "intel-wifi-devices.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The host-visible control registers (the CSR window at the start of BAR0)
 * that power the device up, hand it to the driver and start its firmware.
 *
 * Every register here is 32 bits wide and is written with a read-modify-write
 * of the bits named below, except the address and length registers, which are
 * written whole.
 *
 * - FUNCTION_CONTROL (0x000) carries the ownership handshake, the prepare
 *   request, the power-event enable, the host-wake-from-L1A permission and
 *   the self-boot enable.
 * - RESTART_CONTROL (0x020) carries the whole-device reset and the bus
 *   master stop request and its acknowledgment.
 * - POWER_CONTROL (0x024) carries the active-state request, the keep-awake
 *   request and the clock and sleep indications.
 * - LINK_STATE_CONTROL (0x03c) and LINK_WORKAROUNDS (0x100) tune the PCI
 *   Express link power states (L0s and L1A).
 * - HOST_ANNOUNCE (0x088) is the mailbox in which the driver says that an
 *   operating system driver is present.
 * - LATENCY_TOLERANCE (0x0d4) holds the latency tolerance the device
 *   reports while it boots.
 * - BOOT_CONTEXT_ADDRESS (0x118), LOADER_IMAGE_ADDRESS (0x120) and
 *   LOADER_IMAGE_LENGTH (0x128) tell the device where the boot context and
 *   the image loader are.  The two address registers are 64 bits wide as two
 *   words, and drv_intel_wifi_mmio_publish_gen3() writes the low word first.
 * - DMA_WAIT_TUNING (0x240) holds the DMA engine's wait threshold.  It is a
 *   debug register whose upper half is set to the maximum during power-up to
 *   avoid a hardware error under stress; this driver does so in apm_init.
 * - LINK_POWER_OVERRIDE (0x250) keeps the link awake while bit 31 is set.
 *   The prepare fallback sets it before its first retry; the stop sequence
 *   sets it and clears it again 1 ms later.
 * - STATION_ADDRESS_* (0x380 to 0x38c) hold the station address twice: the
 *   OEM strap copy and the fused (one-time programmable) copy.  Each copy is
 *   two words; the first gives address bytes 0 to 3 from its most
 *   significant byte down, the second gives bytes 4 and 5 from bits 15:0.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (all offsets) and
 * drivers/net/wireless/intel/iwlwifi/pcie/iwl-context-info-v2.h (the boot
 * context and loader image registers).
 *
 * Procedure referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c (iwl_pcie_apm_init,
 * the DMA wait threshold).
 */
#define IWIFI_CSR_FUNCTION_CONTROL		0x000U
#define IWIFI_CSR_RESTART_CONTROL		0x020U
#define IWIFI_CSR_POWER_CONTROL			0x024U
#define IWIFI_CSR_LINK_STATE_CONTROL		0x03cU
#define IWIFI_CSR_HOST_ANNOUNCE			0x088U
#define IWIFI_CSR_LATENCY_TOLERANCE		0x0d4U
#define IWIFI_CSR_LINK_WORKAROUNDS		0x100U
#define IWIFI_CSR_BOOT_CONTEXT_ADDRESS		0x118U
#define IWIFI_CSR_LOADER_IMAGE_ADDRESS		0x120U
#define IWIFI_CSR_LOADER_IMAGE_LENGTH		0x128U
#define IWIFI_CSR_DMA_WAIT_TUNING		0x240U
#define IWIFI_CSR_LINK_POWER_OVERRIDE		0x250U
#define IWIFI_CSR_STATION_ADDRESS_BASE		0x380U
#define IWIFI_STATION_ADDRESS_FUSE_FIRST	0x00U
#define IWIFI_STATION_ADDRESS_FUSE_SECOND	0x04U
#define IWIFI_STATION_ADDRESS_STRAP_FIRST	0x08U
#define IWIFI_STATION_ADDRESS_STRAP_SECOND	0x0cU

/*
 * The bits of those registers, grouped by register.
 *
 * The three ownership bits of FUNCTION_CONTROL are bit 22, bit 27 and bit 28.
 * They are named here after what the driver uses them for: the ownership
 * handshake, the prepare request and the power-event enable.
 *
 * What the driver found about each group:
 * - FUNCTION_CONTROL.  Writing OWNERSHIP_REQUEST asks for the device; the
 *   device grants it by keeping the bit set when read back, within 50 us.
 *   When it does not, the prepare fallback sets PREPARE_REQUEST and asks
 *   again (drv_intel_wifi_mmio_take_ownership()).  HOST_WAKE_FROM_L1A lets
 *   management traffic wake the link and is set in apm_init.  SELF_BOOT is
 *   set last in publish_gen3, after the boot context and loader image are
 *   visible: from then on the device fetches the loader image by itself.
 *   PREPARE_REQUEST and POWER_EVENT_ENABLE are set together during stop.
 * - HOST_ANNOUNCE.  DRIVER_PRESENT (bit 5) is written once ownership has
 *   been granted.
 * - RESTART_CONTROL.  WHOLE_DEVICE resets the device, and the driver waits
 *   5 ms after it before the next access.  BUS_MASTER_STOP_REQUEST asks the
 *   DMA engines to stop, and BUS_MASTER_STOPPED reads back set when they
 *   have; the driver waits 100 us for it and treats a timeout as a warning.
 * - POWER_CONTROL.  ACTIVE_STATE moves the device from its unpowered D0U
 *   state to D0A; CLOCK_STABLE reads set when the MAC clock runs, which is
 *   needed before any periphery register is touched.  KEEP_AWAKE_REQUEST
 *   holds the device awake for register access; the hold is granted when
 *   CLOCK_STABLE is set and ENTERING_SLEEP is clear.
 * - LINK_STATE_CONTROL.  NO_L0S disables L0s without touching L1.
 * - LINK_WORKAROUNDS.  L1A_WAKE keeps the link from entering L0s while it
 *   wakes from L1A for received traffic.
 * - DMA_WAIT_TUNING.  MAXIMUM sets the upper half of the register, the FH
 *   (DMA engine) wait threshold, to its largest value.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_HW_IF_CONFIG_REG_PCI_OWN_SET, CSR_HW_IF_CONFIG_REG_WAKE_ME,
 * CSR_HW_IF_CONFIG_REG_WAKE_ME_PCIE_OWNER_EN and the bits of the other
 * registers), drivers/net/wireless/intel/iwlwifi/pcie/iwl-context-info-v2.h
 * (the self-boot bit) and OpenBSD 0f464d413c50 sys/dev/pci/if_iwxreg.h (the
 * names of the ownership bits).
 *
 * Procedure referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_apm_stop_master) and OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
 * (iwx_apm_stop), the wait for the bus master stop.
 */
#define IWIFI_FUNCTION_HOST_WAKE_FROM_L1A	0x00080000U
#define IWIFI_FUNCTION_OWNERSHIP_REQUEST	0x00400000U
#define IWIFI_FUNCTION_PREPARE_REQUEST		0x08000000U
#define IWIFI_FUNCTION_POWER_EVENT_ENABLE	0x10000000U
#define IWIFI_HOST_ANNOUNCE_DRIVER_PRESENT	0x00000020U
#define IWIFI_RESTART_WHOLE_DEVICE		0x00000080U
#define IWIFI_RESTART_BUS_MASTER_STOPPED	0x00000100U
#define IWIFI_RESTART_BUS_MASTER_STOP_REQUEST	0x00000200U
#define IWIFI_LINK_POWER_OVERRIDE_HOLD_AWAKE	0x80000000U
#define IWIFI_POWER_CLOCK_STABLE		0x00000001U
#define IWIFI_POWER_ACTIVE_STATE		0x00000004U
#define IWIFI_POWER_KEEP_AWAKE_REQUEST		0x00000008U
#define IWIFI_POWER_ENTERING_SLEEP		0x00000010U
#define IWIFI_LINK_STATE_NO_L0S			0x00000002U
#define IWIFI_LINK_WORKAROUND_L1A_WAKE		0x00800000U
#define IWIFI_DMA_WAIT_TUNING_MAXIMUM		0xffff0000U
#define IWIFI_FUNCTION_SELF_BOOT		0x00000002U

/*
 * The latency tolerance the device reports while it boots.
 *
 * A value of about 250 us is written on a discrete (not integrated)
 * AX210-family device to work around latency problems while the device boots;
 * the firmware replaces it later with a smaller value.  The register has two
 * halves, the no-snoop requirement in bits 31:16 and the snoop requirement in
 * bits 15:0; in each half the top bit says the requirement is valid, a 3-bit
 * scale follows (bits 28:26 and 12:10; scale 2 is units of 1024 ns) and the
 * low 10 bits are the value.  The snoop half written here is valid, scale 2,
 * value 250, about 256 us.  The no-snoop half is written as 0x82fa: valid, and
 * with the scale bit placed at bit 25, which lies in the value field, so by
 * that layout it reads as scale 0 and value 762 (762 ns) rather than the 256
 * us of the snoop half.  The device boots with this value on the test
 * machines; it is recorded here as found, not corrected (ws218-p002).
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_LTR_LONG_VAL_AD, the register layout).
 *
 * Procedure referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
 * (iwl_pcie_set_ltr).
 */
#define IWIFI_LATENCY_NO_SNOOP_REQUIRED 0x80000000U
#define IWIFI_LATENCY_NO_SNOOP_UNIT_MICROSECOND 0x02000000U
#define IWIFI_LATENCY_NO_SNOOP_250 0x00fa0000U
#define IWIFI_LATENCY_SNOOP_REQUIRED 0x00008000U
#define IWIFI_LATENCY_SNOOP_UNIT_MICROSECOND 0x00000800U
#define IWIFI_LATENCY_SNOOP_250 0x000000faU
#define IWIFI_LATENCY_BOOT_VALUE                                               \
	(IWIFI_LATENCY_NO_SNOOP_REQUIRED |                                     \
	 IWIFI_LATENCY_NO_SNOOP_UNIT_MICROSECOND |                             \
	 IWIFI_LATENCY_NO_SNOOP_250 | IWIFI_LATENCY_SNOOP_REQUIRED |           \
	 IWIFI_LATENCY_SNOOP_UNIT_MICROSECOND | IWIFI_LATENCY_SNOOP_250)

/*
 * The periphery register that starts the upper CPU, and the bound of the
 * periphery address space.
 *
 * Periphery registers are reached through an indirect window
 * (intel-wifi-pci-mmio.c), and the upper CPU's registers lie at the upper-CPU
 * base (0x300000 on this family) plus their offset.  Writing 1 to
 * UPPER_CPU_START at that base is the last step of publish_gen3; the firmware
 * boot then runs on its own and reports ALIVE.  Periphery addresses are 24
 * bits wide.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (the upper CPU start register and the periphery address bound).
 */
#define IWIFI_PRPH_UPPER_CPU_START 0xa05c44U
#define IWIFI_PRPH_MAX_ADDRESS 0x00ffffffU

/*
 * The timing of the power and ownership sequences.
 *
 * The device's documentation of these delays is not public.  The ownership
 * handshake is polled every 10 us for 50 us.  The prepare fallback retries 10
 * times, polling every 200 us within one 150 ms budget shared by all retries,
 * with 25 ms between retries.  A whole-device reset needs 5 ms; the MAC clock
 * is awaited for at most 25 ms; a keep-awake request is given 2 us before
 * polling and 150 ms in all; the stop sequence waits 1 ms after its prepare
 * request, 5 ms after releasing the link override and at most 100 us for the
 * bus master stop.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_pcie_set_hw_ready, iwl_pcie_prepare_card_hw, iwl_pcie_apm_init,
 * iwl_pcie_apm_stop) and OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
 * (iwx_set_hw_ready, iwx_prepare_card_hw, iwx_apm_init, iwx_apm_stop), the
 * delays of the same sequences.  The shared budget of the prepare retries
 * follows iwx_prepare_card_hw.
 */
#define IWIFI_OWNERSHIP_ACK_TIMEOUT_US 50U
#define IWIFI_OWNERSHIP_ACK_POLL_US 10U
#define IWIFI_PREPARE_SETTLE_US 1000U
#define IWIFI_PREPARE_RETRY_POLL_US 200U
#define IWIFI_PREPARE_TOTAL_POLL_US 150000U
#define IWIFI_PREPARE_RETRY_DELAY_US 25000U
#define IWIFI_PREPARE_RETRY_COUNT 10U
#define IWIFI_SW_RESET_DELAY_US 5000U
#define IWIFI_APM_CLOCK_TIMEOUT_US 25000U
#define IWIFI_NIC_REQUEST_SETTLE_US 2U
#define IWIFI_NIC_OWNERSHIP_TIMEOUT_US 150000U
#define IWIFI_STOP_PREPARE_DELAY_US 1000U
#define IWIFI_STOP_LINK_DELAY_US 5000U
#define IWIFI_STOP_MASTER_TIMEOUT_US 100U
#define IWIFI_GENERAL_POLL_US 10U

/* The length of an 802.11 station address in bytes. */
#define IWIFI_MAC_ADDRESS_SIZE 6U

/*
 * The registers and bits of the BZ register set (Bz, Gl, Sc, Sc2 and their
 * kin).
 *
 * The register at 0x024 changes meaning on this set: the whole-device reset,
 * the power-up request, the keep-awake request and the bus master stop all
 * live in it.  ACCESS_REQUEST (bit 21) holds the device awake for register
 * access and MAC_STATUS (bit 20) reads set when it is.  MAC_INIT (bit 6)
 * moves the device from its unpowered state to its active one.  ROM_START
 * (bit 7) starts the firmware's loader.  MASTER_DISABLE_REQUEST (bit 29)
 * asks the DMA engines to stop and MASTER_DISABLED (bit 28) reads set when
 * they have.  SOFT_RESET (bit 31) resets the whole device.  FUNCTION_SCRATCH
 * (0x02c) must hold 0x01010101 before the loader starts.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (CSR_GP_CNTRL, CSR_FUNC_SCRATCH
 * and CSR_FUNC_SCRATCH_INIT_VALUE, CSR_GP_CNTRL_REG_FLAG_MAC_INIT, _ROM_START,
 * _MAC_STATUS, _BZ_MAC_ACCESS_REQ, _BUS_MASTER_DISABLE_STATUS,
 * _BUS_MASTER_DISABLE_REQ and _SW_RESET).
 */
#define IWIFI_CSR_FUNCTION_SCRATCH		0x02cU
#define IWIFI_FUNCTION_SCRATCH_BOOT_VALUE	0x01010101U
#define IWIFI_POWER_BZ_MAC_INIT			0x00000040U
#define IWIFI_POWER_BZ_ROM_START		0x00000080U
#define IWIFI_POWER_BZ_MAC_STATUS		0x00100000U
#define IWIFI_POWER_BZ_ACCESS_REQUEST		0x00200000U
#define IWIFI_POWER_BZ_MASTER_DISABLED		0x10000000U
#define IWIFI_POWER_BZ_MASTER_DISABLE_REQUEST	0x20000000U
#define IWIFI_POWER_BZ_SOFT_RESET		0x80000000U

/*
 * The timing of the BZ register set's sequences.
 *
 * The software reset and the wait after a bus master stop each take 10 ms,
 * the lower bound of the 10 to 20 ms Linux sleeps.  The clock, the keep-awake
 * grant and the bus master stop use the bounds of the other set (25 ms, 150
 * ms and 100 us); Linux grants a keep-awake request within 15 ms, and the
 * longer bound here is the safer one for a device that is slow to wake.
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (iwl_trans_pcie_sw_reset, iwl_pcie_apm_stop_master,
 * iwl_pcie_gen1_2_activate_nic and _iwl_trans_pcie_grab_nic_access) and
 * pcie/gen1_2/trans-gen2.c (iwl_pcie_gen2_apm_stop).
 */
#define IWIFI_BZ_RESET_DELAY_US 10000U
#define IWIFI_BZ_MASTER_STOP_DELAY_US 10000U

/*
 * The identity registers of a device on the BZ register set.
 *
 * CSR 0x028 holds the hardware revision and CSR 0x09c the radio identity.
 * The periphery words are read once, before the board variant is chosen:
 * the radio's version (0xa2b800), the connectivity unit's chip word
 * (0xa200b0) and, in the upper CPU's window, the OTP word (0xa03098) that
 * tells whether a second band runs at once.  They are reachable only after
 * bit 31 of the window's control word (upper 0xa03030) is set.  A Sc device
 * first requests the CNVR TOP resource (bit 6 of upper 0xa033f8) and waits
 * for its acknowledgement (bit 6 of upper 0xa033fc), polled every 10 us for
 * 50 ms.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (CSR_HW_REV, CSR_HW_RF_ID) and
 * iwl-prph.h (WFPM_CTRL_REG, WFPM_AUX_CTL_AUX_IF_MAC_OWNER_MSK,
 * WFPM_OTP_CFG1_ADDR, CNVI_AUX_MISC_CHIP, SD_REG_VER_GEN2,
 * WFPM_RSRCS_4PHS_REQ_STTS, WFPM_RSRCS_4PHS_ACK_STTS, RSRC_REQ_CNVR_TOP and
 * RSRC_ACK_CNVR_TOP).
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c (get_crf_id and
 * iwl_pci_gen1_2_probe); the 10 us poll interval from iwl-io.c
 * (IWL_POLL_INTERVAL) and the 50 ms bound from get_crf_id.
 */
#define IWIFI_CSR_HARDWARE_REVISION		0x028U
#define IWIFI_CSR_RADIO_IDENTITY		0x09cU
#define IWIFI_PRPH_WINDOW_CONTROL		0xa03030U
#define IWIFI_PRPH_WINDOW_OTP			0xa03098U
#define IWIFI_PRPH_RESOURCE_REQUEST		0xa033f8U
#define IWIFI_PRPH_RESOURCE_ACKNOWLEDGE		0xa033fcU
#define IWIFI_PRPH_CHIP_WORD			0xa200b0U
#define IWIFI_PRPH_RADIO_VERSION		0xa2b800U
#define IWIFI_WINDOW_CONTROL_MAC_OWNER		0x80000000U
#define IWIFI_RESOURCE_CNVR_TOP			0x00000040U
#define IWIFI_RESOURCE_POLL_US			10U
#define IWIFI_RESOURCE_TIMEOUT_US		50000U

/*
 * The values that differ between the register sets in the power sequences.
 *
 * One entry says which register and bit reset the whole device and how long
 * to wait, which bits the power-up sets and which bit says the clock runs,
 * and which bit holds the device awake, which bits say it is.  The AX210 set
 * keeps its reset in RESTART_CONTROL and its power bits low in POWER_CONTROL;
 * the BZ set keeps all of them in POWER_CONTROL.
 */
struct iwifi_power_set {
	uint32_t reset_offset;
	uint32_t reset_bits;
	uint32_t reset_delay_us;
	uint32_t power_up_bits;
	uint32_t clock_ready;
	uint32_t hold_request;
	uint32_t hold_ready;
	uint32_t hold_mask;
};

/*
 * The two entries of the table, in the order of enum intel_wifi_register_set
 * (the AX210 set first, the BZ set second).
 *
 * It is read-only and lives for the whole run; a profile picks its entry with
 * iwifi_power_set_of().
 */
static const struct iwifi_power_set iwifi_power_sets[2] = {
	{
		IWIFI_CSR_RESTART_CONTROL,
		IWIFI_RESTART_WHOLE_DEVICE,
		IWIFI_SW_RESET_DELAY_US,
		IWIFI_POWER_ACTIVE_STATE,
		IWIFI_POWER_CLOCK_STABLE,
		IWIFI_POWER_KEEP_AWAKE_REQUEST,
		IWIFI_POWER_CLOCK_STABLE,
		IWIFI_POWER_CLOCK_STABLE | IWIFI_POWER_ENTERING_SLEEP
	},
	{
		IWIFI_CSR_POWER_CONTROL,
		IWIFI_POWER_BZ_SOFT_RESET,
		IWIFI_BZ_RESET_DELAY_US,
		IWIFI_POWER_BZ_ACCESS_REQUEST | IWIFI_POWER_BZ_MAC_INIT,
		IWIFI_POWER_BZ_MAC_STATUS,
		IWIFI_POWER_BZ_ACCESS_REQUEST,
		IWIFI_POWER_BZ_MAC_STATUS,
		IWIFI_POWER_BZ_MAC_STATUS
	}
};

static int iwifi_profile_valid(const struct intel_wifi_mmio_profile *profile);
static int iwifi_mmio_valid(const struct intel_wifi_mmio *mmio);
static int iwifi_request_ownership(struct intel_wifi_mmio *mmio);
static int iwifi_csr_set_bits(struct intel_wifi_mmio *mmio, uint32_t offset, uint32_t bits);
static int iwifi_csr_read(struct intel_wifi_mmio *mmio, uint32_t offset, uint32_t *value);
static int iwifi_csr_write(struct intel_wifi_mmio *mmio, uint32_t offset, uint32_t value);
static int iwifi_poll_csr(struct intel_wifi_mmio *mmio, uint32_t offset, uint32_t expected, uint32_t mask, uint32_t timeout_us, uint32_t step_us, enum intel_wifi_mmio_wait wait);
static int iwifi_clock(struct intel_wifi_mmio *mmio, uint64_t *time_us);
static int iwifi_delay(struct intel_wifi_mmio *mmio, uint32_t duration_us);
static int iwifi_prepare_fallback(struct intel_wifi_mmio *mmio);
static int iwifi_csr_clear_bits(struct intel_wifi_mmio *mmio, uint32_t offset, uint32_t bits);
static void iwifi_remember_error(int *first_error, int result);
static void iwifi_scrub(void *memory, size_t length);
static int iwifi_read_mac_words(struct intel_wifi_mmio *mmio, uint32_t first_offset, uint32_t second_offset, uint8_t address[IWIFI_MAC_ADDRESS_SIZE]);
static void iwifi_decode_mac_words(uint32_t first, uint32_t second, uint8_t address[IWIFI_MAC_ADDRESS_SIZE]);
static int iwifi_mac_valid(const uint8_t address[IWIFI_MAC_ADDRESS_SIZE]);
static int iwifi_publish_address(struct intel_wifi_mmio *mmio, uint32_t offset, uint64_t address);
static int iwifi_bz_set(const struct intel_wifi_mmio_profile *profile);
static const struct iwifi_power_set *iwifi_power_set_of(const struct intel_wifi_mmio *mmio);
static int iwifi_poll_prph(struct intel_wifi_mmio *mmio, uint32_t address, uint32_t expected, uint32_t timeout_us, uint32_t step_us);
static int iwifi_poll_register(struct intel_wifi_mmio *mmio, int use_prph, uint32_t offset, uint32_t expected, uint32_t mask, uint32_t timeout_us, uint32_t step_us, int wait);
static int iwifi_stop_bz(struct intel_wifi_mmio *mmio);
static int iwifi_prph_set_bits(struct intel_wifi_mmio *mmio, uint32_t address, uint32_t bits);
static int iwifi_read_resource(struct intel_wifi_mmio *mmio, struct intel_wifi_mmio_identity *identity, int *skip);
static int iwifi_read_prph_words(struct intel_wifi_mmio *mmio, struct intel_wifi_mmio_identity *identity);
static uint32_t iwifi_mac_address_base(const struct intel_wifi_mmio *mmio);

/*
 * Initializes one exact-device MMIO state without touching hardware.
 */
int
drv_intel_wifi_mmio_init(
	struct intel_wifi_mmio *mmio,
	const struct intel_wifi_mmio_ops *ops,
	void *argument,
	const struct intel_wifi_mmio_profile *profile)
{
	int valid;

	/* Refuses missing arguments. */
	if (mmio == NULL || ops == NULL || profile == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a backend without register access. */
	if (ops->csr_read32 == NULL || ops->csr_write32 == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a backend without periphery access. */
	if (ops->prph_read32 == NULL || ops->prph_write32 == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a backend without a delay or a clock. */
	if (ops->delay_us == NULL || ops->clock_us == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/*
	 * Refuses a device other than the one the sequences were established
	 * for.
	 */
	valid = iwifi_profile_valid(profile);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Initializes a private, unowned device state. */
	kern_memset(mmio, 0, sizeof(*mmio));
	mmio->ops = ops;
	mmio->argument = argument;
	mmio->profile = *profile;

	/* Succeeded: the state is ready for the ownership handshake. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Acquires PCI ownership through the bounded AX210-family prepare sequence.
 */
int
drv_intel_wifi_mmio_take_ownership(
	struct intel_wifi_mmio *mmio)
{
	int valid;
	int result;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a handshake while the device is held awake. */
	if (mmio->wake_hold_depth != 0U)
		return INTEL_WIFI_MMIO_ORDER;

	/* Starts each attempt from an unpublished state. */
	mmio->prepared = 0;
	mmio->reset_done = 0;
	mmio->apm_ready = 0;
	mmio->master_disable_timed_out = 0;

	/* Tries the ordinary ownership handshake first. */
	result = iwifi_request_ownership(mmio);
	if (result == INTEL_WIFI_MMIO_OK) {
		mmio->prepared = 1;
		return INTEL_WIFI_MMIO_OK;
	}

	/* Reports any failure other than a timeout. */
	if (result != INTEL_WIFI_MMIO_TIMEOUT)
		return result;

	/* Runs the finite wake-and-retry fallback. */
	result = iwifi_prepare_fallback(mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded: the driver owns the device. */
	mmio->prepared = 1;
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Applies the software reset of the register set and its required delay (5 ms
 * on the AX210 set, 10 ms on the BZ set).
 */
int
drv_intel_wifi_mmio_sw_reset(
	struct intel_wifi_mmio *mmio)
{
	const struct iwifi_power_set *set;
	int valid;
	int result;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/*
	 * Refuses a reset before ownership or while the device is held awake.
	 */
	if (!mmio->prepared || mmio->wake_hold_depth != 0U)
		return INTEL_WIFI_MMIO_ORDER;

	/* Invalidates every post-reset readiness assertion. */
	mmio->reset_done = 0;
	mmio->apm_ready = 0;

	/* Requests the reset in the register of the register set. */
	set = iwifi_power_set_of(mmio);
	result = iwifi_csr_set_bits(mmio, set->reset_offset, set->reset_bits);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Observes the documented reset settling time. */
	result = iwifi_delay(mmio, set->reset_delay_us);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded: the device is reset. */
	mmio->reset_done = 1;
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Powers the MAC clock through the bounded APM sequence of the register set.
 */
int
drv_intel_wifi_mmio_apm_init(
	struct intel_wifi_mmio *mmio)
{
	const struct iwifi_power_set *set;
	int valid;
	int result;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a power-up before ownership and reset. */
	if (!mmio->prepared || !mmio->reset_done)
		return INTEL_WIFI_MMIO_ORDER;

	/* Refuses a power-up while the device is held awake. */
	if (mmio->wake_hold_depth != 0U)
		return INTEL_WIFI_MMIO_ORDER;

	/* Keeps L0s from racing L1A receive wakeup. */
	mmio->apm_ready = 0;
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_LINK_WORKAROUNDS,
				    IWIFI_LINK_WORKAROUND_L1A_WAKE);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Raises the DMA engine (FH) wait threshold to its maximum. */
	result = iwifi_csr_set_bits(mmio, IWIFI_CSR_DMA_WAIT_TUNING,
				    IWIFI_DMA_WAIT_TUNING_MAXIMUM);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Permits management traffic to wake the PCIe link. */
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_FUNCTION_CONTROL,
				    IWIFI_FUNCTION_HOST_WAKE_FROM_L1A);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Disables unsupported L0s without disabling L1. */
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_LINK_STATE_CONTROL,
				    IWIFI_LINK_STATE_NO_L0S);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/*
	 * Moves the adapter from D0U into its active power state; on the BZ
	 * set the same write also requests register access.
	 */
	set = iwifi_power_set_of(mmio);
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_POWER_CONTROL,
				    set->power_up_bits);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Lets the init-done request settle where the family needs it. */
	if (mmio->profile.init_done_settle_us != 0U) {
		result = iwifi_delay(mmio, mmio->profile.init_done_settle_us);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;
	}

	/* Waits only for the clock indication required by PRPH access. */
	result = iwifi_poll_csr(mmio,
				IWIFI_CSR_POWER_CONTROL,
				set->clock_ready,
				set->clock_ready,
				IWIFI_APM_CLOCK_TIMEOUT_US,
				IWIFI_GENERAL_POLL_US,
				INTEL_WIFI_MMIO_WAIT_APM_CLOCK);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded: the MAC clock runs. */
	mmio->apm_ready = 1;
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Quiesces bus-master activity and finishes with a software reset, in the
 * order of the register set.
 *
 * Every stage runs even after an earlier one failed; the first failure is
 * reported.
 */
int
drv_intel_wifi_mmio_stop(
	struct intel_wifi_mmio *mmio)
{
	int first_error;
	int valid;
	int result;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Makes every failure fail closed to later MMIO/PRPH users. */
	mmio->wake_hold_depth = 0U;
	mmio->prepared = 0;
	mmio->reset_done = 0;
	mmio->apm_ready = 0;
	first_error = INTEL_WIFI_MMIO_OK;

	/* The BZ register set stops in its own order, without the preamble. */
	if (iwifi_bz_set(&mmio->profile))
		return iwifi_stop_bz(mmio);

	/* Releases a redundant or leaked request to keep the MAC awake. */
	result = iwifi_csr_clear_bits(mmio, IWIFI_CSR_POWER_CONTROL,
				      IWIFI_POWER_KEEP_AWAKE_REQUEST);
	iwifi_remember_error(&first_error, result);

	/*
	 * Holds the link awake and asks the device to prepare for the stop, the
	 * link-power preamble of a device older than the BZ family.
	 *
	 * Procedure referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
	 * (iwx_apm_stop).
	 */
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_LINK_POWER_OVERRIDE,
				    IWIFI_LINK_POWER_OVERRIDE_HOLD_AWAKE);
	iwifi_remember_error(&first_error, result);
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_FUNCTION_CONTROL,
				    IWIFI_FUNCTION_PREPARE_REQUEST | IWIFI_FUNCTION_POWER_EVENT_ENABLE);
	iwifi_remember_error(&first_error, result);
	result = iwifi_delay(mmio, IWIFI_STOP_PREPARE_DELAY_US);
	iwifi_remember_error(&first_error, result);
	result = iwifi_csr_clear_bits(mmio,
				      IWIFI_CSR_LINK_POWER_OVERRIDE,
				      IWIFI_LINK_POWER_OVERRIDE_HOLD_AWAKE);
	iwifi_remember_error(&first_error, result);
	result = iwifi_delay(mmio, IWIFI_STOP_LINK_DELAY_US);
	iwifi_remember_error(&first_error, result);

	/* Stops bus-master DMA and exposes the finite 100-us deadline. */
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_RESTART_CONTROL,
				    IWIFI_RESTART_BUS_MASTER_STOP_REQUEST);
	iwifi_remember_error(&first_error, result);
	result = iwifi_poll_csr(mmio,
				IWIFI_CSR_RESTART_CONTROL,
				IWIFI_RESTART_BUS_MASTER_STOPPED,
				IWIFI_RESTART_BUS_MASTER_STOPPED,
				IWIFI_STOP_MASTER_TIMEOUT_US,
				IWIFI_GENERAL_POLL_US,
				INTEL_WIFI_MMIO_WAIT_MASTER_DISABLED);

	/*
	 * A missed 100-us indication deadline is only a warning, and the
	 * mandatory software reset continues.  The PCI owner has already
	 * disabled bus mastering before a DMA-owning stop reaches here; keep
	 * all actual MMIO, clock, and reset failures fatal.
	 *
	 * Procedure referenced: Linux v6.17
	 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
	 * (iwl_pcie_apm_stop_master) and OpenBSD 0f464d413c50
	 * sys/dev/pci/if_iwx.c (iwx_apm_stop).
	 */
	if (result == INTEL_WIFI_MMIO_TIMEOUT)
		mmio->master_disable_timed_out = 1;
	else
		iwifi_remember_error(&first_error, result);

	/* Returns the adapter to D0U even when an earlier stop stage failed. */
	result = iwifi_csr_clear_bits(mmio,
				      IWIFI_CSR_POWER_CONTROL,
				      IWIFI_POWER_ACTIVE_STATE);
	iwifi_remember_error(&first_error, result);

	/*
	 * Invalidates the stopped firmware generation with the required reset.
	 */
	result = iwifi_csr_set_bits(mmio, IWIFI_CSR_RESTART_CONTROL, IWIFI_RESTART_WHOLE_DEVICE);
	iwifi_remember_error(&first_error, result);
	result = iwifi_delay(mmio, IWIFI_SW_RESET_DELAY_US);
	iwifi_remember_error(&first_error, result);

	/* Reports the first stage that failed. */
	if (first_error != INTEL_WIFI_MMIO_OK)
		return first_error;

	/* Succeeded: the device is stopped and reset. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Acquires nested NIC ownership with a 150-ms outer bound.
 */
int
drv_intel_wifi_mmio_wake_hold(
	struct intel_wifi_mmio *mmio)
{
	const struct iwifi_power_set *set;
	int clear_result;
	int valid;
	int result;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a hold before the MAC clock runs. */
	if (!mmio->apm_ready)
		return INTEL_WIFI_MMIO_ORDER;

	/* Reuses an ownership scope already held by this state. */
	if (mmio->wake_hold_depth != 0U) {
		/* Refuses a depth that would wrap around. */
		if (mmio->wake_hold_depth == (unsigned int)-1)
			return INTEL_WIFI_MMIO_INVALID;

		/* Nests the hold. */
		mmio->wake_hold_depth++;
		return INTEL_WIFI_MMIO_OK;
	}

	/* Requests access. */
	set = iwifi_power_set_of(mmio);
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_POWER_CONTROL,
				    set->hold_request);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/*
	 * Gives the power controller time to react; a failure withdraws the
	 * request.
	 */
	result = iwifi_delay(mmio, IWIFI_NIC_REQUEST_SETTLE_US);
	if (result != INTEL_WIFI_MMIO_OK) {
		/* A failed withdrawal leaves the clock state unknown. */
		clear_result = iwifi_csr_clear_bits(mmio,
						    IWIFI_CSR_POWER_CONTROL,
						    set->hold_request);
		if (clear_result != INTEL_WIFI_MMIO_OK) {
			mmio->apm_ready = 0;
			return clear_result;
		}

		/* Reports the failed delay. */
		return result;
	}

	/* Requires a running clock and a device which is not going to sleep. */
	result = iwifi_poll_csr(mmio,
				IWIFI_CSR_POWER_CONTROL,
				set->hold_ready,
				set->hold_mask,
				IWIFI_NIC_OWNERSHIP_TIMEOUT_US,
				IWIFI_GENERAL_POLL_US,
				INTEL_WIFI_MMIO_WAIT_NIC_OWNERSHIP);
	if (result != INTEL_WIFI_MMIO_OK) {
		/* A failed withdrawal leaves the clock state unknown. */
		clear_result = iwifi_csr_clear_bits(mmio,
						    IWIFI_CSR_POWER_CONTROL,
						    set->hold_request);
		if (clear_result != INTEL_WIFI_MMIO_OK) {
			mmio->apm_ready = 0;
			return clear_result;
		}

		/* Reports the failed wait. */
		return result;
	}

	/* Succeeded: the device stays awake until the hold is released. */
	mmio->wake_hold_depth = 1U;
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Releases one nested NIC ownership reference.
 */
int
drv_intel_wifi_mmio_wake_release(
	struct intel_wifi_mmio *mmio)
{
	const struct iwifi_power_set *set;
	int valid;
	int result;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a release without a hold. */
	if (mmio->wake_hold_depth == 0U)
		return INTEL_WIFI_MMIO_NOT_OWNER;

	/* Retains hardware ownership for an outer caller. */
	mmio->wake_hold_depth--;
	if (mmio->wake_hold_depth != 0U)
		return INTEL_WIFI_MMIO_OK;

	/* Drops the hardware request at the outermost boundary. */
	set = iwifi_power_set_of(mmio);
	result = iwifi_csr_clear_bits(mmio,
				      IWIFI_CSR_POWER_CONTROL,
				      set->hold_request);
	if (result != INTEL_WIFI_MMIO_OK) {
		mmio->apm_ready = 0;
		return result;
	}

	/* Succeeded: the device may sleep again. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Reads the station address transactionally under NIC ownership, from the
 * four CSR words at the row's base (0x380 when the row names none).
 */
int
drv_intel_wifi_mmio_read_mac(
	struct intel_wifi_mmio *mmio,
	uint8_t mac_address[IWIFI_MAC_ADDRESS_SIZE])
{
	uint8_t candidate[IWIFI_MAC_ADDRESS_SIZE];
	uint32_t base;
	int result;
	int unlock_result;
	int valid;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a missing output. */
	if (mac_address == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/* Holds the device awake for the reads. */
	kern_memset(candidate, 0, sizeof(candidate));
	result = drv_intel_wifi_mmio_wake_hold(mmio);
	if (result != INTEL_WIFI_MMIO_OK) {
		iwifi_scrub(candidate, sizeof(candidate));
		return result;
	}

	/* Prefers the OEM strap value when it is a usable unicast address. */
	base = iwifi_mac_address_base(mmio);
	result = iwifi_read_mac_words(mmio,
				      base + IWIFI_STATION_ADDRESS_STRAP_FIRST,
				      base + IWIFI_STATION_ADDRESS_STRAP_SECOND,
				      candidate);

	/* Falls back to the fused value when the strap value is not usable. */
	if (result == INTEL_WIFI_MMIO_OK) {
		/* Reads the fused words in place of an unusable strap value. */
		valid = iwifi_mac_valid(candidate);
		if (!valid) {
			iwifi_scrub(candidate, sizeof(candidate));
			result = iwifi_read_mac_words(mmio,
						      base + IWIFI_STATION_ADDRESS_FUSE_FIRST,
						      base + IWIFI_STATION_ADDRESS_FUSE_SECOND,
						      candidate);
		}
	}

	/* Refuses a fused value that is not usable either. */
	if (result == INTEL_WIFI_MMIO_OK) {
		/* An unusable address is invalid. */
		valid = iwifi_mac_valid(candidate);
		if (!valid)
			result = INTEL_WIFI_MMIO_INVALID;
	}

	/*
	 * Never publishes an address until its ownership reference is released;
	 * a failed release replaces any other result.
	 */
	unlock_result = drv_intel_wifi_mmio_wake_release(mmio);
	if (unlock_result != INTEL_WIFI_MMIO_OK)
		result = unlock_result;

	/* Publishes the address on success and clears the temporary. */
	if (result == INTEL_WIFI_MMIO_OK)
		kern_memcpy(mac_address, candidate, sizeof(candidate));
	iwifi_scrub(candidate, sizeof(candidate));

	/* Reports why no address was published. */
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded: the station address is published. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Reads the station address from two periphery words.
 *
 * The words hold the address in the same order as the AX210 family's CSR
 * words, so the same decoding applies.
 *
 * Procedure referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-nvm-parse.c
 * (iwl_set_hw_address_family_8000 and iwl_flip_hw_address).
 */
int
drv_intel_wifi_mmio_read_mac_prph(
	struct intel_wifi_mmio *mmio,
	uint32_t first_address,
	uint32_t second_address,
	uint8_t mac_address[IWIFI_MAC_ADDRESS_SIZE],
	uint32_t raw[2])
{
	uint8_t candidate[IWIFI_MAC_ADDRESS_SIZE];
	uint32_t first;
	uint32_t second;
	int result;
	int unlock_result;
	int valid;

	/* Refuses an uninitialized state and missing outputs. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid || mac_address == NULL || raw == NULL)
		return INTEL_WIFI_MMIO_INVALID;
	raw[0] = 0U;
	raw[1] = 0U;

	/* Holds the device awake for the reads. */
	first = 0U;
	second = 0U;
	result = drv_intel_wifi_mmio_wake_hold(mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Reads both words. */
	result = drv_intel_wifi_mmio_prph_read32(mmio, first_address, &first);
	if (result == INTEL_WIFI_MMIO_OK)
		result = drv_intel_wifi_mmio_prph_read32(mmio, second_address, &second);

	/* A failed release replaces any other result. */
	unlock_result = drv_intel_wifi_mmio_wake_release(mmio);
	if (unlock_result != INTEL_WIFI_MMIO_OK)
		result = unlock_result;

	/* Decodes the words and refuses an address that is not usable. */
	kern_memset(candidate, 0, sizeof(candidate));
	if (result == INTEL_WIFI_MMIO_OK) {
		iwifi_decode_mac_words(first, second, candidate);
		valid = iwifi_mac_valid(candidate);
		if (!valid) {
			raw[0] = first;
			raw[1] = second;
			result = INTEL_WIFI_MMIO_INVALID;
		}
	}

	/* Publishes a usable address and clears the temporaries. */
	if (result == INTEL_WIFI_MMIO_OK)
		kern_memcpy(mac_address, candidate, sizeof(candidate));
	iwifi_scrub(candidate, sizeof(candidate));
	iwifi_scrub(&first, sizeof(first));
	iwifi_scrub(&second, sizeof(second));

	/* Reports why no address was published. */
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded: the station address is published. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Reads one AX210-family PRPH register while NIC ownership is held.
 */
int
drv_intel_wifi_mmio_prph_read32(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t *value)
{
	int valid;
	int error;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a missing output. */
	if (value == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses an access while the device is not held awake. */
	if (mmio->wake_hold_depth == 0U)
		return INTEL_WIFI_MMIO_NOT_OWNER;

	/* Refuses an address beyond the periphery space. */
	if (address > IWIFI_PRPH_MAX_ADDRESS)
		return INTEL_WIFI_MMIO_INVALID;

	/* Reads the register through the backend. */
	error = mmio->ops->prph_read32(mmio->argument, address, value);
	if (error != 0)
		return INTEL_WIFI_MMIO_IO;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Writes one AX210-family PRPH register while NIC ownership is held.
 */
int
drv_intel_wifi_mmio_prph_write32(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t value)
{
	int valid;
	int error;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses an access while the device is not held awake. */
	if (mmio->wake_hold_depth == 0U)
		return INTEL_WIFI_MMIO_NOT_OWNER;

	/* Refuses an address beyond the periphery space. */
	if (address > IWIFI_PRPH_MAX_ADDRESS)
		return INTEL_WIFI_MMIO_INVALID;

	/* Writes the register through the backend. */
	error = mmio->ops->prph_write32(mmio->argument, address, value);
	if (error != 0)
		return INTEL_WIFI_MMIO_IO;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Publishes preallocated Gen3 context and IML addresses, then starts UMAC.
 */
int
drv_intel_wifi_mmio_publish_gen3(
	struct intel_wifi_mmio *mmio,
	const struct intel_wifi_mmio_boot *boot)
{
	uint32_t boot_control;
	int result;
	int unlock_result;
	int valid;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses missing boot inputs. */
	if (boot == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a start before power-up or while the device is held awake. */
	if (!mmio->apm_ready || mmio->wake_hold_depth != 0U)
		return INTEL_WIFI_MMIO_ORDER;

	/* Refuses unset addresses. */
	if (boot->context_address == 0U || boot->iml_address == 0U)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses an empty loader and one longer than the maximum. */
	if (boot->iml_size == 0U ||
	    boot->iml_size > INTEL_WIFI_MMIO_LOADER_IMAGE_MAX) {
		return INTEL_WIFI_MMIO_INVALID;
	}

	/*
	 * Publishes the context physical address low word before its high word.
	 */
	result = iwifi_publish_address(mmio,
				       IWIFI_CSR_BOOT_CONTEXT_ADDRESS,
				       boot->context_address);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Publishes the IML physical address before its byte length. */
	result = iwifi_publish_address(mmio,
				       IWIFI_CSR_LOADER_IMAGE_ADDRESS,
				       boot->iml_address);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Publishes the loader's length. */
	result = iwifi_csr_write(mmio, IWIFI_CSR_LOADER_IMAGE_LENGTH, boot->iml_size);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/*
	 * Enables automatic function boot only after every boot input is
	 * visible.
	 */
	result = iwifi_csr_read(mmio, IWIFI_CSR_FUNCTION_CONTROL, &boot_control);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;
	boot_control |= IWIFI_FUNCTION_SELF_BOOT;
	result = iwifi_csr_write(mmio, IWIFI_CSR_FUNCTION_CONTROL, boot_control);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/*
	 * The BZ register set boots from the scratch word and the ROM start
	 * bit; it writes neither the latency tolerance nor the upper CPU start.
	 *
	 * Procedure referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
	 * (iwl_trans_pcie_gen2_start_fw).
	 */
	if (iwifi_bz_set(&mmio->profile)) {
		result = iwifi_csr_write(mmio, IWIFI_CSR_FUNCTION_SCRATCH,
					 IWIFI_FUNCTION_SCRATCH_BOOT_VALUE);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;
		result = iwifi_csr_set_bits(mmio, IWIFI_CSR_POWER_CONTROL,
					    IWIFI_POWER_BZ_ROM_START);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;

		/* Succeeded: the firmware boots on its own from here. */
		return INTEL_WIFI_MMIO_OK;
	}

	/* Acquires ownership before the LTR bootstrap and UMAC PRPH write. */
	result = drv_intel_wifi_mmio_wake_hold(mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Applies the non-integrated SO/GF bootstrap latency contract. */
	result = iwifi_csr_write(mmio, IWIFI_CSR_LATENCY_TOLERANCE,
				 IWIFI_LATENCY_BOOT_VALUE);
	if (result != INTEL_WIFI_MMIO_OK) {
		(void)drv_intel_wifi_mmio_wake_release(mmio);
		return result;
	}

	/* Starts UMAC through the supplied, validated PRPH aperture offset. */
	result = drv_intel_wifi_mmio_prph_write32(mmio,
						   mmio->profile.upper_cpu_prph_base + IWIFI_PRPH_UPPER_CPU_START,
						   1U);
	unlock_result = drv_intel_wifi_mmio_wake_release(mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Reports a failed release of the hold. */
	if (unlock_result != INTEL_WIFI_MMIO_OK)
		return unlock_result;

	/* Succeeded: the firmware boots on its own from here. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Reports whether a profile is one of the register sets the sequences were
 * established for (the AX210 set with a So, SoF, Ty or Ma MAC and a Garfield
 * Peak, HR1 or HR2 radio, the BZ set, or the 8000 and 9000 families): 1 when
 * it is, 0 when not.  The radio may be INTEL_WIFI_ANY until it is bound.
 *
 * The register sequences of this layer depend on the MAC family only, so an
 * HR radio takes the sequences of the register set it sits in.
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c (the HR radio
 * types appear only in the radio name of the debug output).
 */
static int
iwifi_profile_valid(
	const struct intel_wifi_mmio_profile *profile)
{
	/* Rejects a missing profile. */
	if (profile == NULL)
		return 0;

	/*
	 * The 8000 and 9000 families: the same ownership, reset and power-up
	 * registers, on any silicon and radio of the family, with the upper
	 * CPU's registers at their plain addresses.
	 */
	if (profile->family == INTEL_WIFI_FAMILY_8000 ||
	    profile->family == INTEL_WIFI_FAMILY_9000) {
		if (profile->upper_cpu_prph_base != 0U)
			return 0;
		return 1;
	}

	/* Rejects a register set other than the AX210 and BZ ones. */
	if (profile->register_set != INTEL_WIFI_REGISTERS_AX210 &&
	    profile->register_set != INTEL_WIFI_REGISTERS_BZ) {
		return 0;
	}

	/* Rejects a radio that runs two bands at once. */
	if (profile->concurrent_bands != 0U)
		return 0;

	/* Rejects another periphery base of the upper CPU. */
	if (profile->upper_cpu_prph_base != INTEL_WIFI_MMIO_UPPER_CPU_PRPH_BASE)
		return 0;

	/*
	 * The BZ set: the families Bz and Sc, the MACs of those generations and
	 * a GF, FM, WH, HR1 or HR2 radio (or none known yet).  Whether the
	 * part is integrated does not change any sequence of this layer.
	 */
	if (profile->register_set == INTEL_WIFI_REGISTERS_BZ) {
		/* Rejects a family that does not run this set. */
		if (profile->family != INTEL_WIFI_FAMILY_BZ &&
		    profile->family != INTEL_WIFI_FAMILY_SC) {
			return 0;
		}

		/* Rejects a MAC that is not of these generations. */
		if (profile->mac_type != INTEL_WIFI_MMIO_MAC_BZ &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_BZ_W &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_GL &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_SC &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_SC2 &&
		    profile->mac_type != INTEL_WIFI_MMIO_MAC_SC2F) {
			return 0;
		}

		/* Rejects another radio. */
		if (profile->rf_type != INTEL_WIFI_MMIO_RF_GF &&
		    profile->rf_type != INTEL_WIFI_MMIO_RF_FM &&
		    profile->rf_type != INTEL_WIFI_MMIO_RF_WH &&
		    profile->rf_type != INTEL_WIFI_MMIO_RF_HR1 &&
		    profile->rf_type != INTEL_WIFI_MMIO_RF_HR2 &&
		    profile->rf_type != INTEL_WIFI_ANY) {
			return 0;
		}

		/* The profile is the expected one. */
		return 1;
	}

	/* Rejects any other family than the AX210 one. */
	if (profile->family != 0U && profile->family != INTEL_WIFI_FAMILY_AX210)
		return 0;

	/* Rejects another MAC type. */
	if (profile->mac_type != INTEL_WIFI_MMIO_MAC_SO &&
	    profile->mac_type != INTEL_WIFI_MMIO_MAC_SOF &&
	    profile->mac_type != INTEL_WIFI_MMIO_MAC_TY &&
	    profile->mac_type != INTEL_WIFI_MMIO_MAC_MA) {
		return 0;
	}

	/* Rejects another radio. */
	if (profile->rf_type != INTEL_WIFI_MMIO_RF_GF &&
	    profile->rf_type != INTEL_WIFI_MMIO_RF_HR1 &&
	    profile->rf_type != INTEL_WIFI_MMIO_RF_HR2 &&
	    profile->rf_type != INTEL_WIFI_ANY) {
		return 0;
	}

	/* Rejects an integrated part. */
	if (profile->integrated != 0U)
		return 0;

	/* The profile is the expected one. */
	return 1;
}

/*
 * Reports whether a state was initialized through the exact profile gate: 1
 * when it was, 0 when not.
 */
static int
iwifi_mmio_valid(
	const struct intel_wifi_mmio *mmio)
{
	int valid;

	/* Rejects a missing state and missing operations. */
	if (mmio == NULL || mmio->ops == NULL)
		return 0;

	/* Rejects a backend without register access. */
	if (mmio->ops->csr_read32 == NULL || mmio->ops->csr_write32 == NULL)
		return 0;

	/* Rejects a backend without periphery access. */
	if (mmio->ops->prph_read32 == NULL || mmio->ops->prph_write32 == NULL)
		return 0;

	/* Rejects a backend without a delay or a clock. */
	if (mmio->ops->delay_us == NULL || mmio->ops->clock_us == NULL)
		return 0;

	/* Rejects a profile other than the expected one. */
	valid = iwifi_profile_valid(&mmio->profile);
	if (!valid)
		return 0;

	/* The state is usable. */
	return 1;
}

/* Requests NIC readiness and announces OS_ALIVE only after acceptance. */
static int
iwifi_request_ownership(
	struct intel_wifi_mmio *mmio)
{
	int result;

	/* Requests ownership. */
	result = iwifi_csr_set_bits(mmio, IWIFI_CSR_FUNCTION_CONTROL,
				    IWIFI_FUNCTION_OWNERSHIP_REQUEST);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Waits for the device to keep the request bit set. */
	result = iwifi_poll_csr(
		mmio, IWIFI_CSR_FUNCTION_CONTROL, IWIFI_FUNCTION_OWNERSHIP_REQUEST,
		IWIFI_FUNCTION_OWNERSHIP_REQUEST, IWIFI_OWNERSHIP_ACK_TIMEOUT_US,
		IWIFI_OWNERSHIP_ACK_POLL_US, INTEL_WIFI_MMIO_WAIT_HW_READY);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Announces the driver. */
	result = iwifi_csr_write(mmio, IWIFI_CSR_HOST_ANNOUNCE,
				 IWIFI_HOST_ANNOUNCE_DRIVER_PRESENT);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded: the driver owns the device. */
	return INTEL_WIFI_MMIO_OK;
}

/* Sets CSR bits through a checked read-modify-write operation. */
static int
iwifi_csr_set_bits(
	struct intel_wifi_mmio *mmio,
	uint32_t offset,
	uint32_t bits)
{
	uint32_t value;
	int result;

	/* Reads the register. */
	result = iwifi_csr_read(mmio, offset, &value);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Writes it back with the bits set. */
	value |= bits;
	result = iwifi_csr_write(mmio, offset, value);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/* Reads one CSR and converts a backend failure into a private result. */
static int
iwifi_csr_read(
	struct intel_wifi_mmio *mmio,
	uint32_t offset,
	uint32_t *value)
{
	int error;

	/* Reads through the backend. */
	error = mmio->ops->csr_read32(mmio->argument, offset, value);
	if (error != 0)
		return INTEL_WIFI_MMIO_IO;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/* Writes one CSR and converts a backend failure into a private result. */
static int
iwifi_csr_write(
	struct intel_wifi_mmio *mmio,
	uint32_t offset,
	uint32_t value)
{
	int error;

	/* Writes through the backend. */
	error = mmio->ops->csr_write32(mmio->argument, offset, value);
	if (error != 0)
		return INTEL_WIFI_MMIO_IO;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/* Polls one CSR against an observable finite deadline. */
static int
iwifi_poll_csr(
	struct intel_wifi_mmio *mmio,
	uint32_t offset,
	uint32_t expected,
	uint32_t mask,
	uint32_t timeout_us,
	uint32_t step_us,
	enum intel_wifi_mmio_wait wait)
{
	int result;

	/* Polls the CSR window. */
	result = iwifi_poll_register(mmio, 0, offset, expected, mask,
				     timeout_us, step_us, (int)wait);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Polls one periphery register of the upper CPU's window (address already
 * includes the window base) for the bits of expected, every step_us for up to
 * timeout_us.  The device must be held awake.  No deadline trace is made.
 */
static int
iwifi_poll_prph(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t expected,
	uint32_t timeout_us,
	uint32_t step_us)
{
	int result;

	/* Polls the periphery window. */
	result = iwifi_poll_register(mmio, 1, address, expected, expected,
				     timeout_us, step_us, 0);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Polls one CSR or periphery register against an observable finite deadline.
 * A wait of 0 makes no deadline trace.
 */
static int
iwifi_poll_register(
	struct intel_wifi_mmio *mmio,
	int use_prph,
	uint32_t offset,
	uint32_t expected,
	uint32_t mask,
	uint32_t timeout_us,
	uint32_t step_us,
	int wait)
{
	uint64_t start;
	uint64_t deadline;
	uint64_t previous;
	uint64_t current;
	uint32_t value;
	uint32_t iteration;
	uint32_t maximum_iterations;
	int result;

	/* Refuses a zero step or timeout. */
	if (step_us == 0U || timeout_us == 0U)
		return INTEL_WIFI_MMIO_INVALID;

	/* Creates a checked absolute deadline. */
	result = iwifi_clock(mmio, &start);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Refuses a deadline that overflows the clock. */
	if ((uint64_t)timeout_us > UINT64_MAX - start)
		return INTEL_WIFI_MMIO_CLOCK;

	/* Lets the backend trace the wait. */
	deadline = start + (uint64_t)timeout_us;
	if (mmio->ops->trace_deadline != NULL && wait != 0) {
		mmio->ops->trace_deadline(mmio->argument,
					  (enum intel_wifi_mmio_wait)wait,
					  start,
					  deadline);
	}

	/* Polls with both absolute-time and iteration bounds. */
	previous = start;
	maximum_iterations = timeout_us / step_us + 2U;
	for (iteration = 0U; iteration < maximum_iterations; iteration++) {
		/* Reads the register of the window. */
		if (use_prph)
			result = drv_intel_wifi_mmio_prph_read32(mmio, offset, &value);
		else
			result = iwifi_csr_read(mmio, offset, &value);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;

		/* The masked bits have the expected value. */
		if ((value & mask) == (expected & mask))
			return INTEL_WIFI_MMIO_OK;

		/* Reads the clock. */
		result = iwifi_clock(mmio, &current);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;

		/* Refuses a clock that went back. */
		if (current < previous)
			return INTEL_WIFI_MMIO_CLOCK;

		/* The deadline has passed. */
		if (current >= deadline)
			return INTEL_WIFI_MMIO_TIMEOUT;

		/* Waits one step. */
		result = iwifi_delay(mmio, step_us);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;

		/* Reads the clock again. */
		result = iwifi_clock(mmio, &current);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;

		/* Refuses a clock that did not advance over the step. */
		if (current <= previous)
			return INTEL_WIFI_MMIO_CLOCK;

		/* Remembers the time for the next step. */
		previous = current;
	}

	/* The iteration bound ran out. */
	return INTEL_WIFI_MMIO_TIMEOUT;
}

/* Reads the monotonic backend clock. */
static int
iwifi_clock(
	struct intel_wifi_mmio *mmio,
	uint64_t *time_us)
{
	int error;

	/* Reads through the backend. */
	error = mmio->ops->clock_us(mmio->argument, time_us);
	if (error != 0)
		return INTEL_WIFI_MMIO_CLOCK;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/* Delays through the checked backend clock source. */
static int
iwifi_delay(
	struct intel_wifi_mmio *mmio,
	uint32_t duration_us)
{
	int error;

	/* Waits through the backend. */
	error = mmio->ops->delay_us(mmio->argument, duration_us);
	if (error != 0)
		return INTEL_WIFI_MMIO_IO;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Runs the finite link-power fallback of the ownership request.
 *
 * Procedure referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
 * (iwx_prepare_card_hw).
 */
static int
iwifi_prepare_fallback(
	struct intel_wifi_mmio *mmio)
{
	uint32_t retry;
	uint32_t polled_us;
	int result;

	/* Keeps the PCIe link awake while requesting ownership. */
	result = iwifi_csr_set_bits(mmio,
				    IWIFI_CSR_LINK_POWER_OVERRIDE,
				    IWIFI_LINK_POWER_OVERRIDE_HOLD_AWAKE);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Lets the link settle. */
	result = iwifi_delay(mmio, IWIFI_PREPARE_SETTLE_US);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Retries within one cumulative 150-ms polling budget. */
	polled_us = 0U;
	for (retry = 0U; retry < IWIFI_PREPARE_RETRY_COUNT; retry++) {
		/* Asks the device to prepare. */
		result = iwifi_csr_set_bits(mmio,
					    IWIFI_CSR_FUNCTION_CONTROL,
					    IWIFI_FUNCTION_PREPARE_REQUEST);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;

		/* Rechecks readiness at 200-us fallback intervals. */
		do {
			/* Tries the handshake; a timeout keeps polling. */
			result = iwifi_request_ownership(mmio);
			if (result == INTEL_WIFI_MMIO_OK)
				return INTEL_WIFI_MMIO_OK;
			if (result != INTEL_WIFI_MMIO_TIMEOUT)
				return result;

			/* Waits one interval of the budget. */
			result = iwifi_delay(mmio, IWIFI_PREPARE_RETRY_POLL_US);
			if (result != INTEL_WIFI_MMIO_OK)
				return result;

			/* Counts the interval against the budget. */
			polled_us += IWIFI_PREPARE_RETRY_POLL_US;
		} while (polled_us < IWIFI_PREPARE_TOTAL_POLL_US);

		/* Separates hardware-prepare attempts by 25 ms. */
		result = iwifi_delay(mmio, IWIFI_PREPARE_RETRY_DELAY_US);
		if (result != INTEL_WIFI_MMIO_OK)
			return result;
	}

	/* Every attempt timed out. */
	return INTEL_WIFI_MMIO_TIMEOUT;
}

/* Clears CSR bits through a checked read-modify-write operation. */
static int
iwifi_csr_clear_bits(
	struct intel_wifi_mmio *mmio,
	uint32_t offset,
	uint32_t bits)
{
	uint32_t value;
	int result;

	/* Reads the register. */
	result = iwifi_csr_read(mmio, offset, &value);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Writes it back with the bits cleared. */
	value &= ~bits;
	result = iwifi_csr_write(mmio, offset, value);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/* Retains the first stop failure while later cleanup stages still run. */
static void
iwifi_remember_error(
	int *first_error,
	int result)
{
	/* Keeps only the first failure. */
	if (*first_error == INTEL_WIFI_MMIO_OK &&
	    result != INTEL_WIFI_MMIO_OK)
		*first_error = result;
}

/* Erases private identity temporaries through an observable byte loop. */
static void
iwifi_scrub(
	void *memory,
	size_t length)
{
	volatile uint8_t *byte;

	/* Clears every byte through a volatile pointer. */
	byte = memory;
	while (length != 0U) {
		*byte++ = 0U;
		length--;
	}
}

/* Reads and decodes one two-word AX210-family MAC-address source. */
static int
iwifi_read_mac_words(
	struct intel_wifi_mmio *mmio,
	uint32_t first_offset,
	uint32_t second_offset,
	uint8_t address[IWIFI_MAC_ADDRESS_SIZE])
{
	uint32_t first;
	uint32_t second;
	int result;

	/* Reads both words; the address is decoded only when both were read. */
	first = 0U;
	second = 0U;
	result = iwifi_csr_read(mmio, first_offset, &first);
	if (result == INTEL_WIFI_MMIO_OK)
		result = iwifi_csr_read(mmio, second_offset, &second);
	if (result == INTEL_WIFI_MMIO_OK)
		iwifi_decode_mac_words(first, second, address);

	/* Clears the raw words. */
	iwifi_scrub(&first, sizeof(first));
	iwifi_scrub(&second, sizeof(second));

	/* Reports a failed read. */
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded: the address is decoded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Decodes the two station address words without relying on host endianness.
 *
 * Procedure referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
 * (iwx_flip_hw_address).
 */
static void
iwifi_decode_mac_words(
	uint32_t first,
	uint32_t second,
	uint8_t address[IWIFI_MAC_ADDRESS_SIZE])
{
	address[0] = (uint8_t)(first >> 24);
	address[1] = (uint8_t)(first >> 16);
	address[2] = (uint8_t)(first >> 8);
	address[3] = (uint8_t)first;
	address[4] = (uint8_t)(second >> 8);
	address[5] = (uint8_t)second;
}

/*
 * Rejects the reserved placeholder address and the zero, broadcast and
 * multicast values.
 *
 * Value referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
 * (iwx_is_valid_mac_addr, the reserved address).
 */
static int
iwifi_mac_valid(
	const uint8_t address[IWIFI_MAC_ADDRESS_SIZE])
{
	/* The addresses a station address must not be. */
	static const uint8_t reserved[IWIFI_MAC_ADDRESS_SIZE] = {
		0x02U, 0xccU, 0xaaU, 0xffU, 0xeeU, 0x00U};
	static const uint8_t zero[IWIFI_MAC_ADDRESS_SIZE] = {0U, 0U, 0U,
							     0U, 0U, 0U};
	static const uint8_t broadcast[IWIFI_MAC_ADDRESS_SIZE] = {
		0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU};
	int compared;

	/* Rejects a group address. */
	if ((address[0] & 1U) != 0U)
		return 0;

	/* Rejects the reserved placeholder. */
	compared = kern_memcmp(address, reserved, sizeof(reserved));
	if (compared == 0)
		return 0;

	/* Rejects the zero address. */
	compared = kern_memcmp(address, zero, sizeof(zero));
	if (compared == 0)
		return 0;

	/* Rejects the broadcast address. */
	compared = kern_memcmp(address, broadcast, sizeof(broadcast));
	if (compared == 0)
		return 0;

	/* The address is usable. */
	return 1;
}

/* Writes a 64-bit DMA address as ordered low and high CSR words. */
static int
iwifi_publish_address(
	struct intel_wifi_mmio *mmio,
	uint32_t offset,
	uint64_t address)
{
	int result;

	/* Writes the low word. */
	result = iwifi_csr_write(mmio, offset, (uint32_t)address);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Writes the high word. */
	result = iwifi_csr_write(mmio, offset + 4U, (uint32_t)(address >> 32));
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Repeats the ownership handshake after a reset without forgetting the reset.
 */
int
drv_intel_wifi_mmio_retake_ownership(
	struct intel_wifi_mmio *mmio)
{
	int valid;
	int result;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Requires a reset after ownership, and the device not held awake. */
	if (!mmio->prepared ||
	    !mmio->reset_done ||
	    mmio->wake_hold_depth != 0U) {
		return INTEL_WIFI_MMIO_ORDER;
	}

	/* The power-up has to be repeated after the handshake. */
	mmio->apm_ready = 0;

	/* Tries the ordinary handshake first, then the fallback. */
	result = iwifi_request_ownership(mmio);
	if (result == INTEL_WIFI_MMIO_TIMEOUT)
		result = iwifi_prepare_fallback(mmio);

	/* A failed handshake leaves the device unowned. */
	if (result != INTEL_WIFI_MMIO_OK) {
		mmio->prepared = 0;
		mmio->reset_done = 0;
		return result;
	}

	/* Succeeded: still owned, and the reset still stands. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Reads one periphery register while the device is not held awake.
 */
int
drv_intel_wifi_mmio_prph_read32_unheld(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t *value)
{
	int valid;
	int error;

	/* Refuses an uninitialized state and a missing output. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid || value == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses an access while the device is held awake. */
	if (mmio->wake_hold_depth != 0U)
		return INTEL_WIFI_MMIO_ORDER;

	/* Refuses an address beyond the periphery space. */
	if (address > IWIFI_PRPH_MAX_ADDRESS)
		return INTEL_WIFI_MMIO_INVALID;

	/* Reads the register through the window. */
	error = mmio->ops->prph_read32(mmio->argument, address, value);
	if (error != 0)
		return INTEL_WIFI_MMIO_IO;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Writes one periphery register while the device is not held awake.
 */
int
drv_intel_wifi_mmio_prph_write32_unheld(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t value)
{
	int valid;
	int error;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses an access while the device is held awake. */
	if (mmio->wake_hold_depth != 0U)
		return INTEL_WIFI_MMIO_ORDER;

	/* Refuses an address beyond the periphery space. */
	if (address > IWIFI_PRPH_MAX_ADDRESS)
		return INTEL_WIFI_MMIO_INVALID;

	/* Writes the register through the window. */
	error = mmio->ops->prph_write32(mmio->argument, address, value);
	if (error != 0)
		return INTEL_WIFI_MMIO_IO;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Reports whether a profile runs the BZ register set: 1 when it does, 0 when
 * not.
 */
static int
iwifi_bz_set(
	const struct intel_wifi_mmio_profile *profile)
{
	/* The BZ set is named by the register set of a Bz or Sc family row. */
	if (profile->register_set != INTEL_WIFI_REGISTERS_BZ)
		return 0;
	if (profile->family != INTEL_WIFI_FAMILY_BZ &&
	    profile->family != INTEL_WIFI_FAMILY_SC) {
		return 0;
	}

	/* The profile runs the BZ set. */
	return 1;
}

/* Picks the power sequence values of the profile's register set. */
static const struct iwifi_power_set *
iwifi_power_set_of(
	const struct intel_wifi_mmio *mmio)
{
	int bz;

	/* The BZ set is the second entry, every other set the first. */
	bz = iwifi_bz_set(&mmio->profile);
	if (bz)
		return &iwifi_power_sets[1];

	/* The AX210 set (and the 8000 and 9000 families) use the first. */
	return &iwifi_power_sets[0];
}

/* The base of the station address words: the row's, or 0x380. */
static uint32_t
iwifi_mac_address_base(
	const struct intel_wifi_mmio *mmio)
{
	/* A row that names no base uses the one of the AX210 family. */
	if (mmio->profile.mac_address_csr == 0U)
		return IWIFI_CSR_STATION_ADDRESS_BASE;

	/* The row's own base. */
	return mmio->profile.mac_address_csr;
}

/* Sets bits of one periphery register through a checked read-modify-write. */
static int
iwifi_prph_set_bits(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t bits)
{
	uint32_t value;
	int result;

	/* Reads the register. */
	result = drv_intel_wifi_mmio_prph_read32(mmio, address, &value);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Writes it back with the bits set. */
	value |= bits;
	result = drv_intel_wifi_mmio_prph_write32(mmio, address, value);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Stops a device on the BZ register set: no hold, a bus master stop, a
 * software reset and the MAC power bit dropped.  Every stage runs even after
 * an earlier one failed; the first failure is reported.
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
 * (iwl_pcie_gen2_apm_stop) and pcie/gen1_2/trans.c
 * (iwl_pcie_apm_stop_master, iwl_trans_pcie_sw_reset).
 */
static int
iwifi_stop_bz(
	struct intel_wifi_mmio *mmio)
{
	int first_error;
	int result;

	/* Releases a request to keep the MAC awake. */
	first_error = INTEL_WIFI_MMIO_OK;
	result = iwifi_csr_clear_bits(mmio, IWIFI_CSR_POWER_CONTROL,
				      IWIFI_POWER_BZ_ACCESS_REQUEST);
	iwifi_remember_error(&first_error, result);

	/* Asks the DMA engines to stop and waits up to 100 us for the answer. */
	result = iwifi_csr_set_bits(mmio, IWIFI_CSR_POWER_CONTROL,
				    IWIFI_POWER_BZ_MASTER_DISABLE_REQUEST);
	iwifi_remember_error(&first_error, result);
	result = iwifi_poll_csr(mmio,
				IWIFI_CSR_POWER_CONTROL,
				IWIFI_POWER_BZ_MASTER_DISABLED,
				IWIFI_POWER_BZ_MASTER_DISABLED,
				IWIFI_STOP_MASTER_TIMEOUT_US,
				IWIFI_GENERAL_POLL_US,
				INTEL_WIFI_MMIO_WAIT_MASTER_DISABLED);

	/* A missed 100-us deadline is only a warning; other failures count. */
	if (result == INTEL_WIFI_MMIO_TIMEOUT)
		mmio->master_disable_timed_out = 1;
	else
		iwifi_remember_error(&first_error, result);

	/* Gives the engines time to settle after the request. */
	result = iwifi_delay(mmio, IWIFI_BZ_MASTER_STOP_DELAY_US);
	iwifi_remember_error(&first_error, result);

	/* Resets the whole device and waits for the reset. */
	result = iwifi_csr_set_bits(mmio, IWIFI_CSR_POWER_CONTROL,
				    IWIFI_POWER_BZ_SOFT_RESET);
	iwifi_remember_error(&first_error, result);
	result = iwifi_delay(mmio, IWIFI_BZ_RESET_DELAY_US);
	iwifi_remember_error(&first_error, result);

	/* Returns the adapter to its unpowered state. */
	result = iwifi_csr_clear_bits(mmio, IWIFI_CSR_POWER_CONTROL,
				      IWIFI_POWER_BZ_MAC_INIT);
	iwifi_remember_error(&first_error, result);

	/* Reports the first stage that failed. */
	if (first_error != INTEL_WIFI_MMIO_OK)
		return first_error;

	/* Succeeded: the device is stopped and reset. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Stores the radio type of the board variant in a profile created with the
 * radio INTEL_WIFI_ANY.
 *
 * A radio is accepted when the register set takes it: GF, HR1 or HR2 on the
 * AX210 set; GF, FM, WH, HR1 or HR2 on the BZ set.  The same radio may be
 * stored again.
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/drv.c (iwl_dev_info_table, the
 * radios each MAC configuration takes).
 */
int
drv_intel_wifi_mmio_bind_radio(
	struct intel_wifi_mmio *mmio,
	uint16_t rf_type)
{
	int accepted;
	int valid;
	int bz;

	/* Refuses an uninitialized state. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses the unknown radio: only a real radio can be bound. */
	if (rf_type == INTEL_WIFI_ANY)
		return INTEL_WIFI_MMIO_INVALID;

	/* Accepts the radio the profile already holds. */
	if (mmio->profile.rf_type == rf_type)
		return INTEL_WIFI_MMIO_OK;

	/* Refuses a profile already bound to another radio. */
	if (mmio->profile.rf_type != INTEL_WIFI_ANY)
		return INTEL_WIFI_MMIO_INVALID;

	/* Learns which radios the register set takes. */
	accepted = 0;
	bz = iwifi_bz_set(&mmio->profile);
	if (bz) {
		if (rf_type == INTEL_WIFI_MMIO_RF_GF ||
		    rf_type == INTEL_WIFI_MMIO_RF_FM ||
		    rf_type == INTEL_WIFI_MMIO_RF_WH ||
		    rf_type == INTEL_WIFI_MMIO_RF_HR1 ||
		    rf_type == INTEL_WIFI_MMIO_RF_HR2) {
			accepted = 1;
		}
	} else if (mmio->profile.register_set == INTEL_WIFI_REGISTERS_AX210) {
		if (rf_type == INTEL_WIFI_MMIO_RF_GF ||
		    rf_type == INTEL_WIFI_MMIO_RF_HR1 ||
		    rf_type == INTEL_WIFI_MMIO_RF_HR2) {
			accepted = 1;
		}
	}

	/* Refuses a radio the register set does not take. */
	if (!accepted)
		return INTEL_WIFI_MMIO_INVALID;

	/* Succeeded: the profile is complete. */
	mmio->profile.rf_type = rf_type;
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Reads the Sc resource request and, when it is set, waits for the grant.
 *
 * Sets *skip when the request bit is clear, so the caller leaves the
 * periphery words alone.  A grant that does not come in time leaves
 * resource_ready 0 and is not an error.
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c (get_crf_id).
 */
static int
iwifi_read_resource(
	struct intel_wifi_mmio *mmio,
	struct intel_wifi_mmio_identity *identity,
	int *skip)
{
	uint32_t request;
	int result;

	/* Reads the resource request status. */
	*skip = 0;
	result = drv_intel_wifi_mmio_prph_read32(mmio,
						 mmio->profile.upper_cpu_prph_base + IWIFI_PRPH_RESOURCE_REQUEST,
						 &request);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Leaves the periphery words alone when nothing was requested. */
	if ((request & IWIFI_RESOURCE_CNVR_TOP) == 0U) {
		*skip = 1;
		return INTEL_WIFI_MMIO_OK;
	}

	/* Waits for the grant of the resource. */
	result = iwifi_poll_prph(mmio,
				 mmio->profile.upper_cpu_prph_base + IWIFI_PRPH_RESOURCE_ACKNOWLEDGE,
				 IWIFI_RESOURCE_CNVR_TOP,
				 IWIFI_RESOURCE_TIMEOUT_US,
				 IWIFI_RESOURCE_POLL_US);
	if (result == INTEL_WIFI_MMIO_OK) {
		identity->resource_ready = 1U;
		return INTEL_WIFI_MMIO_OK;
	}

	/* A grant that does not come is only noted; the reads go on. */
	if (result == INTEL_WIFI_MMIO_TIMEOUT)
		return INTEL_WIFI_MMIO_OK;

	/* Any other failure is the caller's. */
	return result;
}

/*
 * Opens the periphery window and reads the three identity words of the BZ
 * register set.
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c (get_crf_id).
 */
static int
iwifi_read_prph_words(
	struct intel_wifi_mmio *mmio,
	struct intel_wifi_mmio_identity *identity)
{
	int result;

	/* Gives the host access to the periphery registers. */
	result = iwifi_prph_set_bits(mmio,
				     mmio->profile.upper_cpu_prph_base + IWIFI_PRPH_WINDOW_CONTROL,
				     IWIFI_WINDOW_CONTROL_MAC_OWNER);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Reads the radio's version word. */
	result = drv_intel_wifi_mmio_prph_read32(mmio, IWIFI_PRPH_RADIO_VERSION,
						 &identity->crf_id);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Reads the connectivity unit's chip word. */
	result = drv_intel_wifi_mmio_prph_read32(mmio, IWIFI_PRPH_CHIP_WORD,
						 &identity->cnv_id);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Reads the OTP word of the upper CPU's window. */
	result = drv_intel_wifi_mmio_prph_read32(mmio,
						 mmio->profile.upper_cpu_prph_base + IWIFI_PRPH_WINDOW_OTP,
						 &identity->wfpm_id);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Succeeded. */
	return INTEL_WIFI_MMIO_OK;
}

/*
 * Reads the identity words that choose a device's board variant.
 *
 * The AX210 register set reads the two CSR words only.  The BZ set first
 * reads the periphery words (an Sc device after its resource request), then
 * the two CSR words.
 */
int
drv_intel_wifi_mmio_read_identity(
	struct intel_wifi_mmio *mmio,
	struct intel_wifi_mmio_identity *identity)
{
	int release_result;
	int result;
	int valid;
	int skip;
	int bz;

	/* Leaves no stale word behind for a caller that ignores the result. */
	if (identity != NULL)
		kern_memset(identity, 0, sizeof(*identity));

	/* Refuses an uninitialized state and a missing output. */
	valid = iwifi_mmio_valid(mmio);
	if (!valid || identity == NULL)
		return INTEL_WIFI_MMIO_INVALID;

	/* Refuses a read before power-up or while the device is held. */
	if (!mmio->apm_ready || mmio->wake_hold_depth != 0U)
		return INTEL_WIFI_MMIO_ORDER;

	/* Holds the device awake for the reads. */
	result = drv_intel_wifi_mmio_wake_hold(mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return result;

	/* Reads the periphery words of the BZ set. */
	skip = 0;
	bz = iwifi_bz_set(&mmio->profile);
	if (bz && mmio->profile.family == INTEL_WIFI_FAMILY_SC)
		result = iwifi_read_resource(mmio, identity, &skip);
	if (bz && result == INTEL_WIFI_MMIO_OK && !skip)
		result = iwifi_read_prph_words(mmio, identity);

	/* Reads the two CSR words every register set has. */
	if (result == INTEL_WIFI_MMIO_OK) {
		result = iwifi_csr_read(mmio, IWIFI_CSR_HARDWARE_REVISION,
					&identity->hardware_revision);
	}
	if (result == INTEL_WIFI_MMIO_OK) {
		result = iwifi_csr_read(mmio, IWIFI_CSR_RADIO_IDENTITY,
					&identity->radio_identity);
	}

	/* Always releases the hold; the first failure is the one reported. */
	release_result = drv_intel_wifi_mmio_wake_release(mmio);
	if (result == INTEL_WIFI_MMIO_OK)
		result = release_result;

	/* Leaves no partial word behind after a failure. */
	if (result != INTEL_WIFI_MMIO_OK) {
		kern_memset(identity, 0, sizeof(*identity));
		return result;
	}

	/* Succeeded: the words are filled. */
	return INTEL_WIFI_MMIO_OK;
}

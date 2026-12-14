/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private MMIO contract.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_MMIO_H
#define KERN_DRIVERS_INTEL_WIFI_MMIO_H

#include <stdint.h>

/*
 * The device profile of the AX211 the MMIO layer was first established for.
 *
 * drv_intel_wifi_mmio_init() refuses a profile outside the register sets
 * described at struct intel_wifi_mmio_profile, a radio that runs two bands at
 * once, or another periphery base, because the register sequences in
 * intel-wifi-mmio.c were established for those combinations only.  The image
 * loader size is that of the loader record of the pinned AX211 image (13944
 * bytes).
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (MAC type codes 0x37 So and
 * 0x43 SoF, radio kind 0x10d Garfield Peak) and
 * drivers/net/wireless/intel/iwlwifi/cfg/ax210.c (the upper-CPU periphery base
 * 0x300000 of the AX210 family).
 */
#define INTEL_WIFI_MMIO_MAC_SO 0x37U
#define INTEL_WIFI_MMIO_MAC_SOF 0x43U
#define INTEL_WIFI_MMIO_RF_GF 0x10dU
#define INTEL_WIFI_MMIO_UPPER_CPU_PRPH_BASE 0x300000U
#define INTEL_WIFI_MMIO_LOADER_IMAGE_SIZE 13944U

/*
 * The MACs and radios of the generations after So and SoF that the MMIO
 * layer accepts, and the longest image loader it publishes.
 *
 * Ty (0x42) and Ma (0x44) run the AX210 register set; Bz (0x46), Gl (0x47),
 * Sc (0x48), Sc2 (0x49), Sc2F (0x4a) and Bz-W (0x4b) the BZ register set,
 * with a GF, FM (0x112) or WH (0x113) radio; both sets also take the HR
 * radios below.  The loader record of the pinned images is at most 64 KiB;
 * INTEL_WIFI_MMIO_LOADER_IMAGE_SIZE stays the exact length of the AX211's.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (IWL_CFG_MAC_TYPE_TY,
 * _MA, _BZ, _GL, _SC, _SC2, _SC2F, _BZ_W, IWL_CFG_RF_TYPE_FM and _WH).
 */
#define INTEL_WIFI_MMIO_MAC_TY 0x42U
#define INTEL_WIFI_MMIO_MAC_MA 0x44U
#define INTEL_WIFI_MMIO_MAC_BZ 0x46U
#define INTEL_WIFI_MMIO_MAC_GL 0x47U
#define INTEL_WIFI_MMIO_MAC_SC 0x48U
#define INTEL_WIFI_MMIO_MAC_SC2 0x49U
#define INTEL_WIFI_MMIO_MAC_SC2F 0x4aU
#define INTEL_WIFI_MMIO_MAC_BZ_W 0x4bU
#define INTEL_WIFI_MMIO_RF_FM 0x112U
#define INTEL_WIFI_MMIO_RF_WH 0x113U
#define INTEL_WIFI_MMIO_LOADER_IMAGE_MAX 65536U

/*
 * The HR radios, HR2 (0x10a) and HR1 (0x10c), which both register sets take.
 *
 * They repeat the values of INTEL_WIFI_DEVICE_RF_HR2 and _HR1 on purpose, as
 * INTEL_WIFI_MMIO_RF_GF repeats INTEL_WIFI_DEVICE_RF_GF: the MMIO layer does
 * not include the device table header.  The register sequences depend on the
 * MAC family only.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (IWL_CFG_RF_TYPE_HR2 and
 * IWL_CFG_RF_TYPE_HR1).
 */
#define INTEL_WIFI_MMIO_RF_HR2 0x10aU
#define INTEL_WIFI_MMIO_RF_HR1 0x10cU

/* The results of the MMIO layer. */
enum intel_wifi_mmio_result {
	INTEL_WIFI_MMIO_OK = 0,
	INTEL_WIFI_MMIO_INVALID = 1,
	INTEL_WIFI_MMIO_IO = 2,
	INTEL_WIFI_MMIO_TIMEOUT = 3,
	INTEL_WIFI_MMIO_CLOCK = 4,
	INTEL_WIFI_MMIO_ORDER = 5,
	INTEL_WIFI_MMIO_NOT_OWNER = 6
};

/* The bounded waits of the MMIO layer, named for the deadline trace. */
enum intel_wifi_mmio_wait {
	INTEL_WIFI_MMIO_WAIT_HW_READY = 1,
	INTEL_WIFI_MMIO_WAIT_APM_CLOCK = 2,
	INTEL_WIFI_MMIO_WAIT_NIC_OWNERSHIP = 3,
	INTEL_WIFI_MMIO_WAIT_MASTER_DISABLED = 4
};

/*
 * The identity of the device the MMIO layer runs on, and how long its power-up
 * waits after the init-done request before it polls the clock (2 us on the
 * 8000 family, 0 on the others).  family is the device row's family; 0 means
 * the AX210 family, whose exact silicon, radio and periphery base the layer
 * checks.  The 8000 and 9000 families use the same registers for these steps
 * and are accepted whatever their silicon and radio.
 *
 * register_set is the row's enum intel_wifi_register_set (0, the zero value,
 * is the AX210 set).  The AX210 set takes MAC So, SoF, Ty or Ma with a GF,
 * HR1 or HR2 radio, not concurrent-bands, not integrated, upper base
 * 0x300000.  The BZ set takes family BZ or SC, MAC Bz, Bz-W, Gl, Sc, Sc2 or
 * Sc2F, radio GF, FM, WH, HR1 or HR2, not concurrent-bands, upper base
 * 0x300000, integrated or not.  Both
 * sets also take INTEL_WIFI_ANY (0xffff) as the radio of a row that chooses
 * a board variant, until drv_intel_wifi_mmio_bind_radio() stores the
 * variant's radio; the MAC is always exact.  family carries
 * INTEL_WIFI_FAMILY_SC for Sc rows (the resource wait of
 * drv_intel_wifi_mmio_read_identity() keys on it).  mac_address_csr is the
 * base of the four station-address CSR words; 0 means 0x380.
 */
struct intel_wifi_mmio_profile {
	uint8_t family;
	uint16_t mac_type;
	uint16_t rf_type;
	uint8_t concurrent_bands;
	uint8_t integrated;
	uint32_t upper_cpu_prph_base;
	uint32_t init_done_settle_us;
	uint8_t register_set;
	uint16_t mac_address_csr;
};

/*
 * The identity words of a device, read once before its board variant is
 * chosen.
 *
 * hardware_revision is CSR 0x028 and radio_identity CSR 0x09c.  cnv_id
 * (periphery 0xa200b0), crf_id (periphery 0xa2b800) and wfpm_id (upper
 * periphery 0xa03098) are read on the BZ register set only; they are 0 on the
 * AX210 set and when an Sc device did not grant the read (resource_ready 0).
 * resource_ready is 1 on an Sc device whose CNVR TOP resource was granted,
 * else 0.  A value owns nothing; the controller keeps one copy.
 */
struct intel_wifi_mmio_identity {
	uint32_t hardware_revision;
	uint32_t radio_identity;
	uint32_t cnv_id;
	uint32_t crf_id;
	uint32_t wfpm_id;
	uint8_t resource_ready;
};

/*
 * The register access, the delay and the clock the MMIO layer needs from its
 * backend; the deadline trace is optional.
 */
struct intel_wifi_mmio_ops {
	int (*csr_read32)(void *argument, uint32_t offset, uint32_t *value);
	int (*csr_write32)(void *argument, uint32_t offset, uint32_t value);
	int (*prph_read32)(void *argument, uint32_t address, uint32_t *value);
	int (*prph_write32)(void *argument, uint32_t address, uint32_t value);
	int (*delay_us)(void *argument, uint32_t duration_us);
	int (*clock_us)(void *argument, uint64_t *time_us);
	void (*trace_deadline)(void *argument, enum intel_wifi_mmio_wait wait,
			       uint64_t start_us, uint64_t deadline_us);
};

/*
 * What the device needs to start its firmware: the boot context and the loader.
 */
struct intel_wifi_mmio_boot {
	uint64_t context_address;
	uint64_t iml_address;
	uint32_t iml_size;
};

/*
 * The power and ownership state of one device.
 *
 * prepared, reset_done and apm_ready record how far the power-up has come, in
 * that order; a stop clears them.  wake_hold_depth counts the nested holds
 * that keep the device awake for register access.
 */
struct intel_wifi_mmio {
	const struct intel_wifi_mmio_ops *ops;
	void *argument;
	struct intel_wifi_mmio_profile profile;
	unsigned int wake_hold_depth;
	int prepared;
	int reset_done;
	int apm_ready;
	int master_disable_timed_out;
};

int
drv_intel_wifi_mmio_init(
	struct intel_wifi_mmio *mmio,
	const struct intel_wifi_mmio_ops *ops,
	void *argument,
	const struct intel_wifi_mmio_profile *profile);

int
drv_intel_wifi_mmio_take_ownership(
	struct intel_wifi_mmio *mmio);

int
drv_intel_wifi_mmio_sw_reset(
	struct intel_wifi_mmio *mmio);

int
drv_intel_wifi_mmio_apm_init(
	struct intel_wifi_mmio *mmio);

/* Success guarantees a STOP_MASTER request, APM stop, and settled reset. */
int
drv_intel_wifi_mmio_stop(
	struct intel_wifi_mmio *mmio);

int
drv_intel_wifi_mmio_wake_hold(
	struct intel_wifi_mmio *mmio);

int
drv_intel_wifi_mmio_wake_release(
	struct intel_wifi_mmio *mmio);

/*
 * Reads the station address from the four CSR words at
 * profile.mac_address_csr (0x380 when it is 0).
 */
int
drv_intel_wifi_mmio_read_mac(
	struct intel_wifi_mmio *mmio,
	uint8_t mac_address[6]);

/*
 * Reads the station address from two periphery words (the 8000 family keeps
 * the fused address there), holding the device awake for the reads.  The
 * address is published only when it is a usable unicast one; otherwise the
 * result is INVALID and raw holds the two words as read, for the log.  raw is
 * zero after any other result.
 */
int
drv_intel_wifi_mmio_read_mac_prph(
	struct intel_wifi_mmio *mmio,
	uint32_t first_address,
	uint32_t second_address,
	uint8_t mac_address[6],
	uint32_t raw[2]);

int
drv_intel_wifi_mmio_prph_read32(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t *value);

int
drv_intel_wifi_mmio_prph_write32(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t value);

/*
 * Repeats the ownership handshake after a reset without forgetting the reset;
 * the power-up must follow again.
 */
int
drv_intel_wifi_mmio_retake_ownership(
	struct intel_wifi_mmio *mmio);

/*
 * Reads or writes one periphery register while the device is not held awake
 * (the persistence check of the 9000 family, before the MAC clock runs).
 */
int
drv_intel_wifi_mmio_prph_read32_unheld(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t *value);

int
drv_intel_wifi_mmio_prph_write32_unheld(
	struct intel_wifi_mmio *mmio,
	uint32_t address,
	uint32_t value);

/*
 * Publishes the boot context and the image loader and starts the firmware.
 *
 * On the BZ register set no latency-tolerance write and no upper-CPU start
 * write are made; CSR 0x02c receives 0x01010101 and bit 7 of CSR 0x024 is
 * set instead.  The loader length is accepted from 1 to
 * INTEL_WIFI_MMIO_LOADER_IMAGE_MAX on both sets.
 */
int
drv_intel_wifi_mmio_publish_gen3(
	struct intel_wifi_mmio *mmio,
	const struct intel_wifi_mmio_boot *boot);

/*
 * Stores the radio type of the board variant in a profile created with the
 * radio INTEL_WIFI_ANY.
 *
 * Input: mmio (must not be NULL, initialised by drv_intel_wifi_mmio_init());
 * rf_type is the variant's radio type.
 * Output: OK with mmio->profile.rf_type = rf_type, when the profile's radio
 * is INTEL_WIFI_ANY and the register set accepts rf_type (see struct
 * intel_wifi_mmio_profile: GF, HR1 or HR2 on the AX210 set; GF, FM, WH, HR1
 * or HR2 on the BZ set), or when the profile's radio already equals
 * rf_type (a second refresh).  On any error the profile is unchanged.
 * Preconditions: none on the power state.  It touches no register and takes
 * no lock; the caller holds the controller's lifecycle lock.  After it the
 * profile is complete for the boot checks, the transport bind
 * (drv_intel_wifi_trans_gen2_init() copies &mmio->profile) and the PNVM
 * selection.
 * Errors: INTEL_WIFI_MMIO_INVALID for a NULL mmio, rf_type INTEL_WIFI_ANY, a
 * radio the register set does not accept, or a profile already bound to
 * another radio.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/drv.c
 * (iwl_dev_info_table, the radios each MAC configuration takes).
 * Untrusted input: rf_type is only compared.
 */
int
drv_intel_wifi_mmio_bind_radio(
	struct intel_wifi_mmio *mmio,
	uint16_t rf_type);

/*
 * Reads the identity words that choose a device's board variant.
 *
 * Input: mmio (must not be NULL); identity (must not be NULL) receives the
 * words.
 * Output: OK with *identity filled.  AX210 set: CSR 0x028 and 0x09c only (no
 * periphery access); cnv_id, crf_id, wfpm_id and resource_ready are 0.  BZ
 * set, family SC first: upper periphery 0xa033f8 is read; when its bit 6 is
 * clear the four periphery accesses below are skipped (cnv_id, crf_id and
 * wfpm_id stay 0, resource_ready 0); otherwise upper periphery 0xa033fc is
 * polled for bit 6 every 10 us for up to 50 ms, resource_ready is 1 when it
 * was seen and 0 on time-out, and the reads go on either way.  BZ set (both
 * families, unless skipped): bit 31 of upper periphery 0xa03030 is set
 * (read-modify-write), then crf_id (0xa2b800), cnv_id (0xa200b0) and wfpm_id
 * (upper 0xa03098) are read, then the two CSR words.  Upper periphery
 * addresses are accessed at address + upper_cpu_prph_base, 0xa200b0 and
 * 0xa2b800 at their plain addresses.  On any error *identity is zeroed.
 * Preconditions: apm_ready set and no wake hold held; the function takes a
 * hold for the reads and always releases it.
 * Errors: INTEL_WIFI_MMIO_INVALID for NULL arguments; INTEL_WIFI_MMIO_ORDER
 * for a device not yet powered up (apm_ready clear) or a hold already held;
 * otherwise the first error of an access (INTEL_WIFI_MMIO_IO, _TIMEOUT,
 * _CLOCK, _NOT_OWNER).
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (get_crf_id and iwl_pci_gen1_2_probe), iwl-prph.h (WFPM_CTRL_REG,
 * WFPM_AUX_CTL_AUX_IF_MAC_OWNER_MSK, CNVI_AUX_MISC_CHIP, SD_REG_VER_GEN2,
 * WFPM_OTP_CFG1_ADDR, WFPM_RSRCS_4PHS_REQ_STTS, WFPM_RSRCS_4PHS_ACK_STTS,
 * RSRC_REQ_CNVR_TOP and RSRC_ACK_CNVR_TOP) and iwl-io.h
 * (iwl_read_umac_prph_no_grab).
 * Untrusted input: the words are stored as read and never used as an index
 * or a length; the poll is bounded by the clock.
 */
int
drv_intel_wifi_mmio_read_identity(
	struct intel_wifi_mmio *mmio,
	struct intel_wifi_mmio_identity *identity);

#endif

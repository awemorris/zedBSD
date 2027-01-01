/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x firmware start.
 *
 * Declared in mt792x-hw.h.
 *
 * One start (a firmware epoch) resets the chip, brings the rings and the
 * WFDMA up, downloads the patch and the RAM image, waits for the firmware,
 * asks it what the radio can do, sends the regulatory data, sets the MAC up
 * and enables it.  A connac3 chip sets the MAC up before it sends the
 * regulatory data and has no MAC enable.  The stages are logged one line
 * each.  A start that fails is repeated once, after resetting the chip
 * again.  The files are read before the lifecycle lock is taken, because
 * reading sleeps on the file system; every later step runs under the lock,
 * which is held while the firmware's answers are waited for.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/net/wlan-link.h>

#include "mt792x-cmdfw.h"
#include "mt792x-cmdscan.h"
#include "mt792x-hw.h"
#include "mt792x-regd.h"
#include "mt792x-regs.h"
#include "mt792x-txd.h"

/* How many times the whole start is tried: the first try and one more. */
#define FWLOAD_ATTEMPTS 2U

/* How many packets one service of the rings may handle while waiting. */
#define FWLOAD_POLL_BUDGET 32U

/* The sleep between two tries of a command that found no free number. */
#define FWLOAD_RETRY_SLEEP_MIN_US 500U
#define FWLOAD_RETRY_SLEEP_MAX_US 1000U

/* How long the power-on state and the firmware ready state are waited for. */
#define FWLOAD_POWER_ON_TIMEOUT_US 1000000U
#define FWLOAD_READY_TIMEOUT_US 1500000U

/* The tid of a command that belongs to no block-ack preparation. */
#define FWLOAD_TID_NONE 0xffU

/* How many answers have their size logged, for checking the event layout. */
#define FWLOAD_ANSWER_LOG_MAX 4U

/* The longest interface name or PCI address, with its end. */
#define FWLOAD_NAME_MAX 32U

/* How many transmit power channels one command carries, by generation. */
#define FWLOAD_POWER_CHUNK 8U
#define FWLOAD_POWER_CHUNK_CONNAC3 3U

/*
 * How many entries of the fixed-rate table the connac3 MAC set-up fills (the
 * 12 legacy rates); each entry's number and rate word come from
 * drv_mt792x_txd_legacy_rate_code().
 */
#define FWLOAD_FIXED_RATE_COUNT 12U

/*
 * The chip configuration texts of a connac3 start: the firmware's deep
 * sleep off and the two thermal protection settings.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt7925/
 * mcu.c (mt7925_mcu_set_deep_sleep, mt7925_mcu_set_thermal_protect).
 */
#define FWLOAD_CHIP_CONFIG_COUNT 3U
static const char *const fwload_chip_config_text[FWLOAD_CHIP_CONFIG_COUNT] = {
	"KeepFullPwr 1",
	"ThermalProtGband 0 100 90 80 30 1 1 115 105 5",
	"ThermalProtAband 1 100 90 80 30 1 1 115 105 5"
};

/* The CLC tables of a connac3 firmware that carry power rules (index 0 and 1). */
#define FWLOAD_CLC3_INDEX_COUNT 2U

/*
 * The options of the regulatory tables: the scan profile lists the channels
 * that need radar detection (scanned passively only), so the channel domain
 * and the power limits list them too, and the firmware and the driver agree
 * on which channels exist.
 */
#define FWLOAD_REGD_OPTIONS MT792X_REGD_INCLUDE_RADAR

/*
 * The receive length programmed into the MAC, in bytes, and the RTS
 * threshold, in bytes.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/mt7921/
 * init.c (mt7921_mac_init: the receive length and the RTS threshold).
 */
#define FWLOAD_RX_MAX_LENGTH 1536U
#define FWLOAD_RTS_THRESHOLD 0x92bU

/*
 * The values of the band setup: the transmit deadline reference, the
 * receive power reporting mode and its parameter.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_mac.c (mt792x_mac_init_band).
 */
#define FWLOAD_DEADLINE_REFERENCE 0x3fU
#define FWLOAD_RCPI_MODE 0U
#define FWLOAD_RCPI_PARAM 3U

/* How long one wireless table update may stay busy, in microseconds. */
#define FWLOAD_WTBL_UPDATE_TIMEOUT_US 5000U

/*
 * The part of the NIC capability answer the start logs raw: the element
 * walk of the answer (a header of an element count and 2 reserved bytes,
 * then elements of a type word, a length word and data), the PHY element
 * type and the position of its maximum bandwidth byte.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MT_NIC_CAP_PHY) and mt7921/mcu.c
 * (mt7921_mcu_get_nic_capability, mt7921_mcu_parse_phy_cap).
 */
#define FWLOAD_NIC_HEADER_BYTES 4U
#define FWLOAD_NIC_ELEMENT_HEADER_BYTES 8U
#define FWLOAD_NIC_ELEMENT_PHY 0x08U
#define FWLOAD_NIC_PHY_MAX_BANDWIDTH 3U

/* A connac3 element is a 16-bit tag and a 16-bit length that counts the 4 bytes of the two. */
#define FWLOAD_NIC3_ELEMENT_HEADER_BYTES 4U

/*
 * The country of the regulatory data the start sends: the world rules.
 *
 * It is constant for the life of the kernel.
 */
static const char fwload_world_alpha2[2] = { '0', '0' };

/*
 * The scratch space of one start.
 *
 * It is allocated when a start begins and freed when it ends, so the
 * command and answer buffers (2 KiB each) and the regulatory tables stay
 * off the thread's stack.  One start owns it alone.
 */
struct fwload_work {
	uint8_t command[MT792X_MCU_PAYLOAD_MAX];
	uint8_t answer[MT792X_MCU_PAYLOAD_MAX];
	struct mt792x_domain domain;
	struct mt792x_power_limits limits;
	struct mt792x_power_limits chunk;
	struct mt792x_patch_info patch_info;
	struct mt792x_ram_info ram_info;
	struct mt792x_nic_caps nic;
	struct mt792x_fwimage patch;
	struct mt792x_fwimage ram;
	char name[FWLOAD_NAME_MAX];
	uint64_t deadline;
	uint64_t stage_start;
	unsigned answers_logged;
	unsigned clc_rules;
	unsigned clc_skipped;
	unsigned clc_max_segment;
	uint8_t hw_type;
	uint8_t power_seen;
	uint8_t reserved[6];
};

static int fwload_load_files(struct mt792x_controller *controller, struct fwload_work *work);
static void fwload_name(const struct mt792x_controller *controller, char *buffer, size_t capacity);
static void fwload_log_versions(struct fwload_work *work);
static void fwload_stage_done(struct fwload_work *work, const char *stage, int error);
static int fwload_epoch(struct mt792x_controller *controller, struct fwload_work *work, int retry);
static int fwload_stage_power(struct mt792x_controller *controller, struct fwload_work *work, int retry);
static int fwload_stage_patch(struct mt792x_controller *controller, struct fwload_work *work);
static int fwload_patch_sections(struct mt792x_controller *controller, struct fwload_work *work);
static int fwload_stage_ram(struct mt792x_controller *controller, struct fwload_work *work);
static int fwload_stage_ready(struct mt792x_controller *controller);
static int fwload_stage_caps(struct mt792x_controller *controller, struct fwload_work *work);
static int fwload_stage_clc(struct mt792x_controller *controller, struct fwload_work *work);
static int fwload_clc_table(struct mt792x_controller *controller, struct fwload_work *work, const struct mt792x_clc_table *table);
static int fwload_stage_clc3(struct mt792x_controller *controller, struct fwload_work *work);
static int fwload_clc3_table(struct mt792x_controller *controller, struct fwload_work *work, const struct mt792x_clc_table *table);
static int fwload_stage_mac(struct mt792x_controller *controller, struct fwload_work *work);
static int fwload_mac_init(struct mt792x_controller *controller);
static int fwload_mac_init3(struct mt792x_controller *controller);
static void fwload_fixed_rate_write(struct mt792x_controller *controller, unsigned index, uint16_t rate);
static int fwload_chip_config(struct mt792x_controller *controller, struct fwload_work *work);
static void fwload_band_init(struct mt792x_controller *controller, uint8_t band);
static int fwload_stage_radio(struct mt792x_controller *controller, struct fwload_work *work);
static int fwload_send_power(struct mt792x_controller *controller, struct fwload_work *work, uint8_t band, unsigned chunk_max);
static int fwload_download(struct mt792x_controller *controller, struct fwload_work *work, uint32_t address, uint32_t length, uint32_t mode, const uint8_t *bytes);
static int fwload_wait(struct mt792x_controller *controller, struct fwload_work *work, const struct mt792x_mcu_command *command, size_t length, size_t *answer_length, int32_t *status);
static int fwload_async(struct mt792x_controller *controller, struct fwload_work *work, const struct mt792x_mcu_command *command, size_t length);
static int fwload_wait_for_number(struct mt792x_controller *controller, struct fwload_work *work);
static void fwload_log_nic(struct fwload_work *work);
static void fwload_log_phy(struct fwload_work *work, size_t length);
static void fwload_log_phy3(struct fwload_work *work, size_t length);
static void fwload_append(char *buffer, size_t capacity, size_t *position, const char *text);
static void fwload_cleanup(struct mt792x_controller *controller);

/*
 * Brings up the firmware of the controller's row.
 *
 * The files are read before the lifecycle lock is taken.  The start runs
 * under the lock, is repeated once when it fails, and leaves the
 * controller RUNNING on success.  On failure the DMA is disabled, the chip
 * reset and given back to the firmware, and the controller's state is the
 * one it had on entry.
 */
int
drv_mt792x_fwload_run(
	struct mt792x_controller *controller,
	uint64_t deadline_ticks)
{
	struct fwload_work *work;
	enum mt792x_state entry_state;
	uint64_t now;
	unsigned attempt;
	int error;
	int result;

	/* Refuses a missing controller and a row whose start is not built. */
	if (controller == NULL)
		return EINVAL;
	if (controller->row == NULL)
		return EINVAL;
	if (controller->row->gen != MT792X_GEN_CONNAC2 &&
	    controller->row->gen != MT792X_GEN_CONNAC3)
		return ENOTSUP;

	/* Allocates the scratch space of the start. */
	work = kern_malloc(sizeof(*work));
	if (work == NULL)
		return ENOMEM;

	kern_memset(work, 0, sizeof(*work));
	work->deadline = deadline_ticks;
	fwload_name(controller, work->name, sizeof(work->name));

	/* Reads and describes the two files before the lock is taken. */
	error = fwload_load_files(controller, work);
	if (error != 0) {
		drv_mt792x_fwimage_release(&work->ram);
		drv_mt792x_fwimage_release(&work->patch);
		kern_free(work);

		return error;
	}

	/* Takes the lifecycle lock for the whole start. */
	mutex_lock(&controller->lifecycle_lock);

	/* Refuses a controller that is already running or in the middle of one. */
	entry_state = controller->state;
	if (entry_state != MT792X_STATE_ATTACHED &&
	    entry_state != MT792X_STATE_PUBLISHED &&
	    entry_state != MT792X_STATE_STOPPED_FOR_RESTART) {
		mutex_unlock(&controller->lifecycle_lock);
		drv_mt792x_fwimage_release(&work->ram);
		drv_mt792x_fwimage_release(&work->patch);
		kern_free(work);

		return EBUSY;
	}

	/*
	 * A command that expires while the state is STARTING is not latched
	 * as a fatal cause; the start fails instead.
	 */
	controller->state = MT792X_STATE_STARTING;
	controller->fwload_attempts = 0U;
	controller->fwload_clc_rules = 0U;
	controller->fwload_power_seen = 0U;

	/* Tries the start, and once more when the first try failed. */
	error = EIO;
	for (attempt = 0U;
	     attempt < FWLOAD_ATTEMPTS;
	     attempt++) {
		controller->fwload_attempts = (uint8_t)(attempt + 1U);
		work->answers_logged = 0U;
		work->clc_rules = 0U;
		work->clc_skipped = 0U;
		work->clc_max_segment = 0U;

		error = fwload_epoch(controller, work, (int)attempt);
		if (error == 0)
			break;

		/* A start that ran out of time is not repeated. */
		now = clock_ticks();
		if (now >= work->deadline)
			break;

		if (attempt + 1U < FWLOAD_ATTEMPTS)
			kern_logf("mt792x: %s firmware start failed error=%d, trying again\n", work->name, error);
	}

	/* Keeps what the start learned, or gives the chip back when it failed. */
	if (error != 0) {
		fwload_cleanup(controller);
		controller->state = entry_state;

		/* Tells the caller whether time or the firmware was the cause. */
		result = EIO;
		now = clock_ticks();
		if (now >= work->deadline)
			result = ETIMEDOUT;
	} else {
		controller->ram_info = work->ram_info;
		controller->patch_info = work->patch_info;
		controller->nic = work->nic;
		controller->hw_type = work->hw_type;
		controller->firmware_cnm = 0U;
		if (work->ram_info.has_features != 0U &&
		    (work->ram_info.features & MT792X_FW_FEATURE_CHANNEL_CONTEXT) != 0U)
			controller->firmware_cnm = 1U;

		controller->fwload_clc_rules = (uint16_t)work->clc_rules;
		controller->fwload_power_seen = work->power_seen;
		controller->state = MT792X_STATE_RUNNING;
		result = 0;
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Returns the files and the scratch space. */
	drv_mt792x_fwimage_release(&work->ram);
	drv_mt792x_fwimage_release(&work->patch);
	kern_free(work);

	/* Reports why the start failed. */
	if (result != 0)
		return result;

	/* Succeeded: the firmware runs and the controller is RUNNING. */
	return 0;
}

/* Reads the patch and the RAM image and describes them. */
static int
fwload_load_files(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	enum mt792x_gen gen;
	int error;

	gen = controller->row->gen;

	/* Reads the patch file. */
	error = drv_mt792x_fwimage_load(&controller->row->patch, &work->patch);
	if (error != 0)
		return error;

	/* Reads the RAM image. */
	error = drv_mt792x_fwimage_load(&controller->row->ram, &work->ram);
	if (error != 0)
		return error;

	/* Describes the patch's sections. */
	error = drv_mt792x_fwfile_patch_parse(gen, work->patch.bytes, work->patch.size, &work->patch_info);
	if (error != 0) {
		kern_logf("mt792x: %s firmware patch file is damaged error=%d\n", work->name, error);
		return EIO;
	}

	/* Describes the RAM image's regions. */
	error = drv_mt792x_fwfile_ram_parse(gen, work->ram.bytes, work->ram.size, &work->ram_info);
	if (error != 0) {
		kern_logf("mt792x: %s firmware ram file is damaged error=%d\n", work->name, error);
		return EIO;
	}

	/* Says which firmware is about to be loaded. */
	fwload_log_versions(work);

	/* Succeeded: both files are in memory and described. */
	return 0;
}

/* Writes the interface name, or the PCI address when there is no interface yet. */
static void
fwload_name(
	const struct mt792x_controller *controller,
	char *buffer,
	size_t capacity)
{
	/* Names the interface when the controller has one. */
	if (controller->net_device != NULL && controller->net_device->name[0] != '\0') {
		kern_snprintf(buffer, capacity, "%s", controller->net_device->name);
		return;
	}

	/* Names the PCI function otherwise. */
	kern_snprintf(buffer, capacity, "%04x:%02x:%02x.%x",
		      (unsigned)controller->identity.segment,
		      (unsigned)controller->identity.bus,
		      (unsigned)controller->identity.device,
		      (unsigned)controller->identity.function);
}

/* Logs the versions, the build dates, the feature byte and the channel context flag. */
static void
fwload_log_versions(
	struct fwload_work *work)
{
	unsigned features;
	unsigned cnm;

	/* The names come from the file; the copies are ended here. */
	work->ram_info.version[sizeof(work->ram_info.version) - 1U] = '\0';
	work->ram_info.build_date[sizeof(work->ram_info.build_date) - 1U] = '\0';
	work->patch_info.build_date[sizeof(work->patch_info.build_date) - 1U] = '\0';

	/* Reads the feature byte and whether the firmware runs channel contexts. */
	features = 0U;
	cnm = 0U;
	if (work->ram_info.has_features != 0U) {
		features = work->ram_info.features;
		if ((features & MT792X_FW_FEATURE_CHANNEL_CONTEXT) != 0U)
			cnm = 1U;
	}

	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s firmware ram %s built %s patch built %s features 0x%02x cnm %u\n",
		work->name, work->ram_info.version, work->ram_info.build_date,
		work->patch_info.build_date, features, cnm);
}

/* Logs the end of one stage with its result and how long it took. */
static void
fwload_stage_done(
	struct fwload_work *work,
	const char *stage,
	int error)
{
	uint64_t now;
	uint64_t elapsed_ms;

	/* Measures the stage and starts the clock of the next one. */
	now = clock_ticks();
	elapsed_ms = kern_ticks_to_ms(now - work->stage_start);
	work->stage_start = now;

	/* A stage that failed names itself on the console; one that passed is a diagnostic. */
	if (error != 0) {
		kern_logf("mt792x: %s firmware stage=%s result=%d ms=%u\n",
			  work->name, stage, error, (unsigned)elapsed_ms);
		return;
	}
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s firmware stage=%s result=%d ms=%u\n",
		work->name, stage, error, (unsigned)elapsed_ms);
}

/* Runs the stages of one start, stopping at the first that fails. */
static int
fwload_epoch(
	struct mt792x_controller *controller,
	struct fwload_work *work,
	int retry)
{
	int error;

	work->stage_start = clock_ticks();

	/* Resets the chip, brings the rings up and powers the firmware's processor. */
	error = fwload_stage_power(controller, work, retry);
	fwload_stage_done(work, "power", error);
	if (error != 0)
		return error;

	/* Downloads the patch. */
	error = fwload_stage_patch(controller, work);
	fwload_stage_done(work, "patch", error);
	if (error != 0)
		return error;

	/* Downloads the RAM image and starts it. */
	error = fwload_stage_ram(controller, work);
	fwload_stage_done(work, "ram", error);
	if (error != 0)
		return error;

	/* Waits for the firmware to say it is ready. */
	error = fwload_stage_ready(controller);
	fwload_stage_done(work, "ready", error);
	if (error != 0)
		return error;

	/* Asks the radio's capabilities and the module's hardware type. */
	error = fwload_stage_caps(controller, work);
	fwload_stage_done(work, "caps", error);
	if (error != 0)
		return error;

	/* Connac2 sends the regulatory power rules before the MAC is set up. */
	if (controller->row->gen != MT792X_GEN_CONNAC3) {
		error = fwload_stage_clc(controller, work);
		fwload_stage_done(work, "clc", error);
		if (error != 0)
			return error;
	}

	/* Sets the MAC up. */
	error = fwload_stage_mac(controller, work);
	fwload_stage_done(work, "mac", error);
	if (error != 0)
		return error;

	/* Connac3 sends them after it, just before the channel domain. */
	if (controller->row->gen == MT792X_GEN_CONNAC3) {
		error = fwload_stage_clc(controller, work);
		fwload_stage_done(work, "clc", error);
		if (error != 0)
			return error;
	}

	/* Enables the MAC (connac2) and sends the channel domain, powers, receive path and LED. */
	error = fwload_stage_radio(controller, work);
	fwload_stage_done(work, "radio", error);
	if (error != 0)
		return error;

	/* Succeeded: the firmware runs and the radio is set up. */
	return 0;
}

/*
 * Resets the chip, sets the rings up and asks the firmware's processor to
 * power on.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_core.c (mt792x_load_firmware, the power-on wait), mt7921/init.c
 * (__mt7921_init_hardware, the firmware operation mode), mt7921/pci.c
 * (mt7921_pci_probe and mt7921_dma_init: the reset, then the DMA disable
 * before the rings) and mt7921/pci_mcu.c (mt7921e_mcu_init: driver
 * ownership again before the firmware download).
 */
static int
fwload_stage_power(
	struct mt792x_controller *controller,
	struct fwload_work *work,
	int retry)
{
	struct mt792x_mcu_command command;
	size_t length;
	int error;

	/* Starts the transport of a new firmware epoch. */
	drv_mt792x_mcuq_start(controller);

	/* Stops a DMA that a failed try left running. */
	if (retry != 0)
		(void)drv_mt792x_dma_disable(controller, 1);

	/* Takes the chip from the firmware. */
	error = drv_mt792x_driver_own(controller);
	if (error != 0)
		return error;

	/* Resets the Wi-Fi subsystem. */
	error = drv_mt792x_wfsys_reset(controller);
	if (error != 0)
		return error;

	/*
	 * Stops the DMA, lets traffic bypass the scheduler and resets the DMA
	 * logic after the reset and before the rings are written, as the
	 * reference driver's DMA set-up does.
	 */
	error = drv_mt792x_dma_disable(controller, 1);
	if (error != 0)
		return error;

	/* Sets the rings up. */
	error = drv_mt792x_dma_setup(controller);
	if (error != 0)
		return error;

	/* Enables the DMA and the interrupt masks. */
	error = drv_mt792x_dma_enable(controller);
	if (error != 0)
		return error;

	/*
	 * Takes the chip from the firmware again: the subsystem reset gave the
	 * top low-power register back to the firmware, and the DMA does not
	 * fetch the MCU ring until the driver owns it.
	 */
	error = drv_mt792x_driver_own(controller);
	if (error != 0)
		return error;

	/* Asks for the normal operating mode of the firmware, before it is downloaded (connac3 has no such word). */
	if (controller->row->gen == MT792X_GEN_CONNAC2)
		drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_SW_MODE, MT792X_SW_MODE_NORMAL);

	/* Builds the command that powers the firmware's processor on. */
	error = drv_mt792x_cmd_power_on_build(controller->row->gen, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Sends it; the firmware does not answer. */
	error = fwload_async(controller, work, &command, length);
	if (error != 0)
		return error;

	/* Waits for the power-on state; the reference driver goes on without it. */
	error = drv_mt792x_mmio_poll(&controller->mmio, MT792X_REG_FW_STATE, MT792X_FW_STATE_FIELD_MASK, MT792X_FW_STATE_POWER_ON, FWLOAD_POWER_ON_TIMEOUT_US);
	if (error != 0) {
		work->power_seen = 0U;
		kern_logf("mt792x: %s firmware power-on state not seen error=%d\n", work->name, error);
	} else {
		work->power_seen = 1U;
	}

	/* Succeeded: the rings run and the firmware's processor was asked to power on. */
	return 0;
}

/*
 * Takes the patch lock and downloads the patch.
 *
 * A chip that already holds the patch answers the lock request with
 * "loaded"; the patch is then skipped and the lock is not given back.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac2_load_patch).
 */
static int
fwload_stage_patch(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	struct mt792x_mcu_command command;
	size_t length;
	size_t answer_length;
	int32_t status;
	int error;

	/* Builds the request for the patch lock. */
	error = drv_mt792x_cmd_patch_lock_build(controller->row->gen, 1, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Asks for the lock. */
	error = fwload_wait(controller, work, &command, length, &answer_length, &status);
	if (error != 0)
		return error;

	/* The chip already has the patch: nothing to download, nothing to give back. */
	if (status == (int32_t)MT792X_PATCH_LOCK_LOADED)
		return 0;

	/* Any other answer than "taken" means the patch cannot be loaded now. */
	if (status != (int32_t)MT792X_PATCH_LOCK_TAKEN)
		return EAGAIN;

	/* Downloads the sections and finishes the patch. */
	error = fwload_patch_sections(controller, work);
	if (error != 0)
		return error;

	/* Builds the request that gives the lock back. */
	error = drv_mt792x_cmd_patch_lock_build(controller->row->gen, 0, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Gives the lock back. */
	error = fwload_wait(controller, work, &command, length, &answer_length, &status);
	if (error != 0)
		return error;

	/* The chip must say the lock was given back. */
	if (status != (int32_t)MT792X_PATCH_LOCK_GIVEN_BACK)
		return EAGAIN;

	/* Succeeded: the patch is downloaded and the lock is given back. */
	return 0;
}

/* Downloads every section of the patch and finishes the patch. */
static int
fwload_patch_sections(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	const struct mt792x_patch_section *section;
	struct mt792x_mcu_command command;
	size_t length;
	size_t answer_length;
	int32_t status;
	unsigned index;
	int error;

	/* Sends each section: its download request, then its bytes. */
	for (index = 0U;
	     index < work->patch_info.section_count;
	     index++) {
		section = &work->patch_info.sections[index];

		/* Refuses a section that is not inside the file. */
		if ((uint64_t)section->offset + (uint64_t)section->length > (uint64_t)work->patch.size)
			return EINVAL;

		error = fwload_download(controller, work, section->address, section->length, section->mode, work->patch.bytes + section->offset);
		if (error != 0)
			return error;
	}

	/* Builds the command that finishes the patch. */
	error = drv_mt792x_cmd_patch_finish_build(controller->row->gen, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Finishes the patch; the answer's status byte is not examined. */
	error = fwload_wait(controller, work, &command, length, &answer_length, &status);
	if (error != 0)
		return error;

	/* Succeeded: every section is downloaded. */
	return 0;
}

/*
 * Downloads the RAM image's regions and starts the firmware.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac2_load_ram).
 */
static int
fwload_stage_ram(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	const struct mt792x_ram_region *region;
	struct mt792x_mcu_command command;
	size_t length;
	size_t answer_length;
	uint32_t option;
	int32_t status;
	unsigned index;
	int error;

	/* Sends each region the chip must receive. */
	for (index = 0U;
	     index < work->ram_info.region_count;
	     index++) {
		region = &work->ram_info.regions[index];

		/* A region the chip must not receive stays in the file. */
		if (region->download == 0U)
			continue;

		/* Refuses a region that is not inside the file. */
		if ((uint64_t)region->offset + (uint64_t)region->length > (uint64_t)work->ram.size)
			return EINVAL;

		error = fwload_download(controller, work, region->address, region->length, region->mode, work->ram.bytes + region->offset);
		if (error != 0)
			return error;
	}

	/* Chooses whether the firmware starts at the override address. */
	option = 0U;
	if (work->ram_info.has_override != 0U)
		option = MT792X_FW_START_USE_ADDRESS;

	/* Builds the command that starts the firmware. */
	error = drv_mt792x_cmd_firmware_start_build(controller->row->gen, work->ram_info.override_address, option, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Starts the firmware. */
	error = fwload_wait(controller, work, &command, length, &answer_length, &status);
	if (error != 0)
		return error;

	/* Succeeded: the firmware is started. */
	return 0;
}

/* Waits for the firmware's processor to report ready. */
static int
fwload_stage_ready(
	struct mt792x_controller *controller)
{
	int error;

	/* Waits for both ready bits. */
	error = drv_mt792x_mmio_poll(&controller->mmio, MT792X_REG_FW_STATE, MT792X_FW_STATE_N9_READY, MT792X_FW_STATE_N9_READY, FWLOAD_READY_TIMEOUT_US);
	if (error != 0)
		return EIO;

	/* Succeeded: the firmware is ready for commands. */
	return 0;
}

/*
 * Reads the radio's capabilities and the module's hardware type.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (mt7921_mcu_get_nic_capability, mt7921_load_clc) and
 * mt7925/mcu.c (mt7925_mcu_get_nic_capability, mt7925_mcu_read_eeprom,
 * mt7925_mcu_fw_log_2_host).
 */
static int
fwload_stage_caps(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	struct mt792x_mcu_command command;
	size_t length;
	size_t answer_length;
	uint32_t efuse_offset;
	int32_t status;
	int error;

	/* Builds the capability query. */
	error = drv_mt792x_cmd_nic_capability_build(controller->row->gen, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Asks the firmware what the radio can do. */
	error = fwload_wait(controller, work, &command, length, &answer_length, &status);
	if (error != 0)
		return error;

	/* Reads the answer. */
	error = drv_mt792x_cmd_nic_capability_parse(controller->row->gen, work->answer, answer_length, &work->nic);
	if (error != 0)
		return EIO;

	/* Logs the radio and the PHY's raw maximum bandwidth. */
	fwload_log_nic(work);
	if (controller->row->gen == MT792X_GEN_CONNAC3)
		fwload_log_phy3(work, answer_length);
	else
		fwload_log_phy(work, answer_length);

	/* Builds the query of the module's hardware type, which sits at another efuse offset on connac3. */
	efuse_offset = MT792X_EFUSE_HW_TYPE;
	if (controller->row->gen == MT792X_GEN_CONNAC3)
		efuse_offset = MT792X_EFUSE_HW_TYPE_CONNAC3;

	error = drv_mt792x_cmd_efuse_read_build(controller->row->gen, efuse_offset, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Reads the efuse block that holds it. */
	error = fwload_wait(controller, work, &command, length, &answer_length, &status);
	if (error != 0)
		return error;

	/* Picks the hardware type byte out of the answer. */
	error = drv_mt792x_cmd_efuse_read_parse(controller->row->gen, efuse_offset, work->answer, answer_length, &work->hw_type);
	if (error != 0)
		return EIO;

	kern_logf_debug(KERN_LOG_CLASS_NET, "mt792x: %s efuse hardware type 0x%02x\n", work->name, (unsigned)work->hw_type);

	/*
	 * A connac3 firmware is told not to send its log to the host, so that
	 * the log does not fill the event ring; its answer is not waited for.
	 */
	if (controller->row->gen == MT792X_GEN_CONNAC3) {
		error = drv_mt792x_cmd_fw_log_build(controller->row->gen, 0, work->command, sizeof(work->command), &length, &command);
		if (error != 0)
			return error;

		error = fwload_async(controller, work, &command, length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the radio and the hardware type are known. */
	return 0;
}

/*
 * Sends the world rules of the power tables that fit this module.
 *
 * A firmware without a CLC region sends nothing.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (mt7921_load_clc) and mt76_connac_mcu.c
 * (mt76_connac_mcu_set_clc).
 */
static int
fwload_stage_clc(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	struct mt792x_clc_table table;
	size_t cursor;
	int applies;
	int error;

	/* A connac3 firmware has another table form. */
	if (controller->row->gen == MT792X_GEN_CONNAC3)
		return fwload_stage_clc3(controller, work);

	/* A firmware without CLC tables has nothing to send. */
	if (work->ram_info.has_clc == 0U)
		return 0;

	/* Visits each table of the CLC region. */
	cursor = 0U;
	for (;;) {
		error = drv_mt792x_fwfile_clc_next(work->ram.bytes, work->ram.size, &work->ram_info, &cursor, &table);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;

		/* Skips a power table made for another module type. */
		applies = drv_mt792x_fwfile_clc_table_applies(&table, work->hw_type);
		if (applies == 0)
			continue;

		error = fwload_clc_table(controller, work, &table);
		if (error != 0)
			return error;
	}

	kern_logf_debug(KERN_LOG_CLASS_NET, "mt792x: %s clc rules sent %u\n", work->name, work->clc_rules);

	/* Succeeded: every world rule of the matching tables is sent. */
	return 0;
}

/* Sends every world rule of one CLC table. */
static int
fwload_clc_table(
	struct mt792x_controller *controller,
	struct fwload_work *work,
	const struct mt792x_clc_table *table)
{
	struct mt792x_clc_rule rule;
	struct mt792x_mcu_command command;
	size_t cursor;
	size_t length;
	int error;

	/* Visits each rule of the world country. */
	cursor = 0U;
	for (;;) {
		error = drv_mt792x_fwfile_clc_rule_next(work->ram.bytes, work->ram.size, table, fwload_world_alpha2, &cursor, &rule);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;

		/* Builds the command that carries the rule. */
		error = drv_mt792x_cmd_clc_build(controller->row->gen, table->index, rule.alpha2, rule.type, work->ram.bytes + rule.data_offset, rule.data_length, work->command, sizeof(work->command), &length, &command);
		if (error != 0)
			return error;

		/* Sends it; the firmware does not answer. */
		error = fwload_async(controller, work, &command, length);
		if (error != 0)
			return error;

		work->clc_rules++;
	}

	/* Succeeded: the table's world rules are sent. */
	return 0;
}

/*
 * Sends the world rules of the connac3 power tables that fit this module.
 *
 * The tables with index 0 and 1 whose type matches the module's hardware
 * type are sent, the first of each index only.  A firmware without a CLC
 * region, a matching table or a world rule sends nothing and the start goes
 * on; so does a table the walk cannot read (it is logged).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_load_clc, mt7925_mcu_set_clc, __mt7925_mcu_set_clc).
 */
static int
fwload_stage_clc3(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	struct mt792x_clc_table table;
	size_t cursor;
	unsigned sent;
	int applies;
	int error;

	/* A firmware without a CLC region has nothing to send. */
	if (work->ram_info.has_clc == 0U) {
		kern_logf_debug(KERN_LOG_CLASS_NET, "mt792x: %s clc rules sent 0 (no clc region)\n", work->name);
		return 0;
	}

	/* Visits each table of the CLC region. */
	cursor = 0U;
	sent = 0U;
	for (;;) {
		error = drv_mt792x_fwfile_clc_next(work->ram.bytes, work->ram.size, &work->ram_info, &cursor, &table);
		if (error == ENOENT)
			break;
		if (error != 0) {
			kern_logf("mt792x: %s clc table walk stopped error=%d\n", work->name, error);
			break;
		}

		/* Skips a table that is not a power table of this module. */
		applies = drv_mt792x_fwfile_clc3_table_applies(&table, work->hw_type);
		if (applies == 0)
			continue;

		/* Only the first table of each index is sent. */
		if (table.index >= FWLOAD_CLC3_INDEX_COUNT)
			continue;
		if ((sent & (1U << table.index)) != 0U)
			continue;
		sent |= 1U << table.index;

		error = fwload_clc3_table(controller, work, &table);
		if (error != 0)
			return error;
	}

	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s clc rules sent %u max segment %u skipped %u\n", work->name,
		work->clc_rules, work->clc_max_segment, work->clc_skipped);

	/* Succeeded: every world rule of the first matching tables is sent. */
	return 0;
}

/*
 * Sends every world rule of one connac3 CLC table.
 *
 * A rule whose segment does not fit a command is logged with the segment's
 * length and skipped.
 */
static int
fwload_clc3_table(
	struct mt792x_controller *controller,
	struct fwload_work *work,
	const struct mt792x_clc_table *table)
{
	struct mt792x_clc_rule rule;
	struct mt792x_mcu_command command;
	size_t cursor;
	size_t length;
	int error;

	/* Visits each rule of the world country. */
	cursor = 0U;
	for (;;) {
		error = drv_mt792x_fwfile_clc3_rule_next(work->ram.bytes, work->ram.size, table, fwload_world_alpha2, &cursor, &rule);
		if (error == ENOENT)
			break;
		if (error != 0) {
			kern_logf("mt792x: %s clc table %u rules stopped error=%d\n", work->name, (unsigned)table->index, error);
			break;
		}

		/* Builds the command that carries the rule's segment. */
		error = drv_mt792x_cmd_clc3_build(controller->row->gen, table->index, table->version, rule.alpha2, rule.type, work->ram.bytes + rule.data_offset, rule.data_length, work->command, sizeof(work->command), &length, &command);

		/* A segment that does not fit is skipped and told. */
		if (error == EINVAL) {
			work->clc_skipped++;
			kern_logf("mt792x: %s clc table %u rule skipped, segment %u bytes\n", work->name, (unsigned)table->index, (unsigned)rule.data_length);
			continue;
		}
		if (error != 0)
			return error;

		/* Sends it; the answer is not waited for. */
		error = fwload_async(controller, work, &command, length);
		if (error != 0)
			return error;

		work->clc_rules++;
		if (rule.data_length > work->clc_max_segment)
			work->clc_max_segment = (unsigned)rule.data_length;
	}

	/* Succeeded: the table's world rules are sent. */
	return 0;
}

/*
 * Tells the firmware to use the chip's efuse and sets the MAC up.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/init.c (__mt7921_init_hardware, mt7921_mac_init).
 */
static int
fwload_stage_mac(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	struct mt792x_mcu_command command;
	size_t length;
	size_t answer_length;
	int32_t status;
	int error;

	/* Builds the efuse mode command. */
	error = drv_mt792x_cmd_efuse_mode_build(controller->row->gen, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Tells the firmware to read its configuration from the efuse. */
	error = fwload_wait(controller, work, &command, length, &answer_length, &status);
	if (error != 0)
		return error;

	/* Writes the MAC's registers. */
	error = fwload_mac_init(controller);
	if (error != 0)
		return error;

	/* Builds the RTS threshold command. */
	error = drv_mt792x_cmd_rts_threshold_build(controller->row->gen, FWLOAD_RTS_THRESHOLD, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Sends it; the answer is not waited for. */
	error = fwload_async(controller, work, &command, length);
	if (error != 0)
		return error;

	/* Succeeded: the MAC is set up. */
	return 0;
}

/*
 * Writes the MAC's registers.
 *
 * The host receives frames without de-aggregation and header translation,
 * so those two are switched off (the reference driver switches them on).
 * A wireless table entry that does not finish its update is logged and
 * skipped, not an error, as in the reference driver.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/init.c (mt7921_mac_init) and mt7921/mac.c (mt7921_mac_wtbl_update).
 */
static int
fwload_mac_init(
	struct mt792x_controller *controller)
{
	struct mt792x_mmio *mmio;
	unsigned entry;
	int error;

	mmio = &controller->mmio;

	/* Connac3 has other registers. */
	if (controller->row->gen == MT792X_GEN_CONNAC3)
		return fwload_mac_init3(controller);

	/* Refuses a generation whose registers are not these. */
	if (controller->row->gen != MT792X_GEN_CONNAC2)
		return ENOTSUP;

	/* Sets the longest frame the receive path accepts. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_RX_MAX_LEN, MT792X_RX_MAX_LEN_MASK, FWLOAD_RX_MAX_LENGTH << MT792X_RX_MAX_LEN_SHIFT);

	/* Switches off the hardware A-MSDU split and the header translation. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_RX_DEAGG_CTRL, MT792X_RX_DEAGG_ENABLE | MT792X_RX_HDR_TRANS_ENABLE, 0U);

	/* Clears the administration counters of every wireless table entry. */
	for (entry = 0U;
	     entry < MT792X_WTBL_ENTRY_COUNT;
	     entry++) {
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_WTBL_UPDATE, MT792X_WTBL_UPDATE_INDEX_MASK, entry | MT792X_WTBL_UPDATE_CLEAR_COUNTERS);

		error = drv_mt792x_mmio_poll(mmio, MT792X_REG_WTBL_UPDATE, MT792X_WTBL_UPDATE_BUSY, 0U, FWLOAD_WTBL_UPDATE_TIMEOUT_US);
		if (error != 0)
			kern_logf("mt792x: wireless table entry %u update did not finish\n", entry);
	}

	/* Sets both bands up. */
	fwload_band_init(controller, 0U);
	fwload_band_init(controller, 1U);

	/* Succeeded: the MAC's registers are written. */
	return 0;
}

/*
 * Writes the MAC's registers of a connac3 chip.
 *
 * As on connac2 the host receives frames without de-aggregation and header
 * translation, so those two are switched off (the reference driver switches
 * the de-aggregation on).  The wireless table's administration counters are
 * cleared through the connac3 update register, both bands are set up as on
 * connac2, and the fixed-rate table is filled with the 12 legacy rates.  The
 * completion of a fixed-rate write is not waited for, as in the reference
 * driver.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/init.c (mt7925_mac_init, mt7925_mac_init_basic_rates) and
 * mt7925/mac.c (mt7925_mac_wtbl_update, mt7925_mac_set_fixed_rate_table).
 */
static int
fwload_mac_init3(
	struct mt792x_controller *controller)
{
	struct mt792x_mmio *mmio;
	uint16_t entry_number;
	uint16_t rate;
	unsigned entry;
	int error;

	mmio = &controller->mmio;

	/* Sets the longest frame the receive path accepts. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_RX_MAX_LEN_CONNAC3, MT792X_RX_MAX_LEN_MASK, FWLOAD_RX_MAX_LENGTH << MT792X_RX_MAX_LEN_SHIFT);

	/* Switches off the hardware A-MSDU split and the header translation. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_RX_DEAGG_CTRL_CONNAC3, MT792X_RX_DEAGG_ENABLE | MT792X_RX_HDR_TRANS_ENABLE, 0U);

	/* Clears the administration counters of every wireless table entry. */
	for (entry = 0U;
	     entry < MT792X_WTBL_ENTRY_COUNT;
	     entry++) {
		drv_mt792x_mmio_rmw32(mmio, MT792X_REG_WTBL_UPDATE_CONNAC3, MT792X_WTBL_UPDATE_INDEX_MASK_CONNAC3, entry | MT792X_WTBL_UPDATE_CLEAR_COUNTERS_CONNAC3);

		error = drv_mt792x_mmio_poll(mmio, MT792X_REG_WTBL_UPDATE_CONNAC3, MT792X_WTBL_UPDATE_BUSY, 0U, FWLOAD_WTBL_UPDATE_TIMEOUT_US);
		if (error != 0)
			kern_logf("mt792x: wireless table entry %u update did not finish\n", entry);
	}

	/* Sets both bands up. */
	fwload_band_init(controller, 0U);
	fwload_band_init(controller, 1U);

	/* Fills the fixed-rate table with the legacy rates, in the rate order of the link. */
	for (entry = 0U;
	     entry < FWLOAD_FIXED_RATE_COUNT;
	     entry++) {
		entry_number = drv_mt792x_txd_legacy_rate_code(MT792X_GEN_CONNAC3, entry);
		rate = drv_mt792x_txd_legacy_rate_code(MT792X_GEN_CONNAC2, entry);
		if (entry_number == 0xffffU || rate == 0xffffU)
			return EINVAL;

		fwload_fixed_rate_write(controller, entry_number, rate);
	}

	/* Succeeded: the MAC's registers are written. */
	return 0;
}

/* Writes one entry of the fixed-rate table: the rate word, the speed-estimate select, then the control word. */
static void
fwload_fixed_rate_write(
	struct mt792x_controller *controller,
	unsigned index,
	uint16_t rate)
{
	struct mt792x_mmio *mmio;

	mmio = &controller->mmio;

	drv_mt792x_mmio_write32(mmio, MT792X_REG_WTBL_ITDR0, rate);
	drv_mt792x_mmio_write32(mmio, MT792X_REG_WTBL_ITDR1, MT792X_WTBL_SPE_IDX_SEL);
	drv_mt792x_mmio_write32(mmio, MT792X_REG_WTBL_ITCR, MT792X_WTBL_ITCR_WRITE | MT792X_WTBL_ITCR_EXECUTE | (uint32_t)index);
}

/*
 * Sets up one band of the MAC: transmit deadline insertion, airtime and
 * duration reporting, the receive length with the group 5 descriptors
 * switched off, and the receive power reporting.
 *
 * The group 5 receive descriptor (the rate report) is switched off because
 * the reference driver does so for a hardware problem; the driver reads
 * the signal strength from group 3.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_mac.c (mt792x_mac_init_band).
 */
static void
fwload_band_init(
	struct mt792x_controller *controller,
	uint8_t band)
{
	struct mt792x_mmio *mmio;
	uint32_t clear;
	uint32_t set;

	mmio = &controller->mmio;

	/* Inserts the transmit deadline into frames. */
	set = FWLOAD_DEADLINE_REFERENCE | MT792X_TMAC_CTCR0_INSERT_DEADLINE | MT792X_TMAC_CTCR0_INSERT_DEADLINE_VHT_SMPDU;
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_TMAC_CTCR0(band), MT792X_TMAC_CTCR0_DEADLINE_REFERENCE_MASK, set);

	/* Enables the receive time and airtime counters. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_RMAC_MIB_TIME(band), 0U, MT792X_RMAC_MIB_RX_TIME_ENABLE);
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_RMAC_MIB_AIRTIME(band), 0U, MT792X_RMAC_MIB_RX_TIME_ENABLE);

	/* Enables the transmit and receive duration reports. */
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_MIB_SCR1(band), 0U, MT792X_MIB_TX_DURATION_ENABLE | MT792X_MIB_RX_DURATION_ENABLE);

	/* Sets the receive length and switches the group 5 descriptors off. */
	clear = MT792X_BAND_DMA_MAX_RX_LEN_MASK | MT792X_BAND_DMA_RXD_GROUP5_ENABLE;
	set = FWLOAD_RX_MAX_LENGTH << MT792X_BAND_DMA_MAX_RX_LEN_SHIFT;
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_BAND_DMA_CONTROL(band), clear, set);

	/* Filters out frames that are no response and reports the instantaneous signal. */
	clear = MT792X_WTBLOFF_RCPI_MODE_MASK | MT792X_WTBLOFF_RCPI_PARAM_MASK;
	set = (FWLOAD_RCPI_MODE << MT792X_WTBLOFF_RCPI_MODE_SHIFT) | (FWLOAD_RCPI_PARAM << MT792X_WTBLOFF_RCPI_PARAM_SHIFT);
	drv_mt792x_mmio_rmw32(mmio, MT792X_REG_WTBLOFF_RX_CONTROL(band), clear, set);
}

/*
 * Enables the MAC and sends the channel domain, the transmit powers, the
 * receive path and the radio LED.
 *
 * A connac3 firmware has no MAC enable, receive path or LED command (their
 * builders say so with ENOTSUP and the step is skipped), takes its transmit
 * powers three channels at a time and is then given its chip configuration
 * texts.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/main.c (__mt7921_start) and mt7925/main.c (mt7925_start).
 */
static int
fwload_stage_radio(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	struct mt792x_mcu_command command;
	struct mt792x_channel_info channel;
	size_t length;
	size_t answer_length;
	unsigned chunk_max;
	int32_t status;
	int error;

	/* Builds the command that enables the MAC; connac3 has none. */
	error = drv_mt792x_cmd_mac_enable_build(controller->row->gen, 1, work->command, sizeof(work->command), &length, &command);
	if (error != 0 && error != ENOTSUP)
		return error;

	/* Enables the MAC. */
	if (error == 0) {
		error = fwload_wait(controller, work, &command, length, &answer_length, &status);
		if (error != 0)
			return error;
	}

	/* Builds the channel domain from the world table. */
	error = drv_mt792x_regd_domain(FWLOAD_REGD_OPTIONS, &work->domain);
	if (error != 0)
		return error;

	error = drv_mt792x_cmd_domain_build(controller->row->gen, &work->domain, work->command, sizeof(work->command), &length, &command);
	if (error != 0)
		return error;

	/* Sends the channel domain; its answer, if any, is not waited for. */
	error = fwload_async(controller, work, &command, length);
	if (error != 0)
		return error;

	/* Sends the transmit power limits of each band the radio has. */
	chunk_max = FWLOAD_POWER_CHUNK;
	if (controller->row->gen == MT792X_GEN_CONNAC3)
		chunk_max = FWLOAD_POWER_CHUNK_CONNAC3;

	if (work->nic.has_2ghz != 0U) {
		error = fwload_send_power(controller, work, WLAN_BAND_2GHZ, chunk_max);
		if (error != 0)
			return error;
	}

	if (work->nic.has_5ghz != 0U) {
		error = fwload_send_power(controller, work, WLAN_BAND_5GHZ, chunk_max);
		if (error != 0)
			return error;
	}

	/*
	 * Sets the receive path on the first 2.4 GHz channel at 20 MHz, as the
	 * reference driver does before any channel is chosen.
	 */
	kern_memset(&channel, 0, sizeof(channel));
	channel.band = WLAN_BAND_2GHZ;
	channel.primary = 1U;
	channel.center = 1U;
	channel.width_code = WLAN_LINK_WIDTH_20;
	channel.tx_streams = work->nic.tx_streams;
	channel.rx_stream_mask = (uint8_t)((1U << work->nic.rx_streams) - 1U);

	error = drv_mt792x_cmd_channel_build(controller->row->gen, &channel, 1, work->command, sizeof(work->command), &length, &command);
	if (error != 0 && error != ENOTSUP)
		return error;

	/* Sets the receive path; connac3 has no such command. */
	if (error == 0) {
		error = fwload_wait(controller, work, &command, length, &answer_length, &status);
		if (error != 0)
			return error;
	}

	/* Builds the command that enables the radio LED; connac3 has none. */
	error = drv_mt792x_cmd_led_build(controller->row->gen, MT792X_LED_CONTROL_ENABLE, work->command, sizeof(work->command), &length, &command);
	if (error != 0 && error != ENOTSUP)
		return error;

	/* Enables the LED control; the answer is not waited for. */
	if (error == 0) {
		error = fwload_async(controller, work, &command, length);
		if (error != 0)
			return error;

		/* Builds the command that lights the LED. */
		error = drv_mt792x_cmd_led_build(controller->row->gen, MT792X_LED_ON, work->command, sizeof(work->command), &length, &command);
		if (error != 0)
			return error;

		/* Lights the LED; the answer is not waited for. */
		error = fwload_async(controller, work, &command, length);
		if (error != 0)
			return error;
	}

	/* Gives a connac3 firmware its chip configuration. */
	if (controller->row->gen == MT792X_GEN_CONNAC3) {
		error = fwload_chip_config(controller, work);
		if (error != 0)
			return error;
	}

	/* Succeeded: the radio is set up. */
	return 0;
}

/*
 * Sends the chip configuration texts of a connac3 firmware: the deep sleep
 * off and the two thermal protection settings.  The firmware is not
 * expected to answer.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_chip_config).
 */
static int
fwload_chip_config(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	struct mt792x_mcu_command command;
	size_t length;
	unsigned index;
	int error;

	/* Sends each text. */
	for (index = 0U;
	     index < FWLOAD_CHIP_CONFIG_COUNT;
	     index++) {
		error = drv_mt792x_cmd_chip_config_build(controller->row->gen, fwload_chip_config_text[index], work->command, sizeof(work->command), &length, &command);
		if (error != 0)
			return error;

		error = fwload_async(controller, work, &command, length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the chip is configured. */
	return 0;
}

/*
 * Sends the transmit power limits of one band in commands of at most
 * chunk_max channels (eight on connac2, three on connac3), the last of the
 * band marked as the last.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_rate_txpower_band) and mt7925/mcu.c
 * (mt7925_mcu_rate_txpower_band).
 */
static int
fwload_send_power(
	struct mt792x_controller *controller,
	struct fwload_work *work,
	uint8_t band,
	unsigned chunk_max)
{
	struct mt792x_mcu_command command;
	size_t length;
	unsigned offset;
	unsigned count;
	unsigned index;
	int error;

	/* Reads the limits of the band from the world table. */
	error = drv_mt792x_regd_power(FWLOAD_REGD_OPTIONS, band, &work->limits);
	if (error != 0)
		return error;

	/* Sends the band in chunks. */
	offset = 0U;
	while (offset < work->limits.count) {
		/* Takes the next chunk of channels. */
		count = work->limits.count - offset;
		if (count > chunk_max)
			count = chunk_max;

		kern_memset(&work->chunk, 0, sizeof(work->chunk));
		work->chunk.band = work->limits.band;
		work->chunk.count = (uint8_t)count;
		for (index = 0U;
		     index < count;
		     index++)
			work->chunk.channels[index] = work->limits.channels[offset + index];

		/* The firmware takes the band's table as complete with the last chunk. */
		if (offset + count == work->limits.count)
			work->chunk.last = 1U;

		/* Builds the command. */
		error = drv_mt792x_cmd_tx_power_build(controller->row->gen, &work->chunk, work->command, sizeof(work->command), &length, &command);
		if (error != 0)
			return error;

		/* Sends it; its answer, if any, is not waited for. */
		error = fwload_async(controller, work, &command, length);
		if (error != 0)
			return error;

		offset += count;
	}

	/* Succeeded: the band's limits are sent. */
	return 0;
}

/* Opens the download of one section or region and sends its bytes. */
static int
fwload_download(
	struct mt792x_controller *controller,
	struct fwload_work *work,
	uint32_t address,
	uint32_t length,
	uint32_t mode,
	const uint8_t *bytes)
{
	struct mt792x_mcu_command command;
	size_t command_length;
	size_t answer_length;
	int32_t status;
	int error;

	/* Builds the request that opens the download. */
	error = drv_mt792x_cmd_download_open_build(controller->row->gen, address, length, mode, work->command, sizeof(work->command), &command_length, &command);
	if (error != 0)
		return error;

	/* Opens the download. */
	error = fwload_wait(controller, work, &command, command_length, &answer_length, &status);
	if (error != 0)
		return error;

	/* Sends the bytes on the firmware download ring. */
	error = drv_mt792x_mcuq_scatter(controller, bytes, length, work->deadline);
	if (error != 0)
		return error;

	/* Succeeded: the section or region is sent. */
	return 0;
}

/*
 * Sends the command whose payload is in work->command and waits for its
 * answer, which goes to work->answer.
 *
 * A caller deadline that passes first is a timeout here: the start has no
 * use for a command left running.  The size of the first few answers'
 * payloads is logged.
 */
static int
fwload_wait(
	struct mt792x_controller *controller,
	struct fwload_work *work,
	const struct mt792x_mcu_command *command,
	size_t length,
	size_t *answer_length,
	int32_t *status)
{
	int error;

	/* Starts from "no answer" in case the command fails. */
	*answer_length = 0U;
	*status = 0;

	/* Sends the command, trying again while no sequence number is free. */
	for (;;) {
		error = drv_mt792x_mcuq_send_wait(controller, command, work->command, length, work->deadline, work->answer, sizeof(work->answer), answer_length, status);
		if (error != ENOBUFS)
			break;

		error = fwload_wait_for_number(controller, work);
		if (error != 0)
			return error;
	}

	/* A command still waiting for its answer when the deadline passed is a timeout. */
	if (error == EINPROGRESS)
		return ETIMEDOUT;
	if (error != 0)
		return error;

	/* Logs how large the first answers' payloads are. */
	if (work->answers_logged < FWLOAD_ANSWER_LOG_MAX) {
		work->answers_logged++;
		kern_logf("mt792x: %s firmware answer %u command 0x%04x payload bytes %u status %d\n",
			  work->name, work->answers_logged, (unsigned)command->id,
			  (unsigned)*answer_length, (int)*status);
	}

	/* Succeeded: the command was answered. */
	return 0;
}

/*
 * Sends the command whose payload is in work->command without waiting for
 * an answer.
 *
 * Its answer, if the firmware sends one, is dropped by the transport.
 */
static int
fwload_async(
	struct mt792x_controller *controller,
	struct fwload_work *work,
	const struct mt792x_mcu_command *command,
	size_t length)
{
	int error;

	/* Sends the command, trying again while no sequence number is free. */
	for (;;) {
		error = drv_mt792x_mcuq_send_async(controller, command, work->command, length, MT792X_MCU_PURPOSE_IGNORE, FWLOAD_TID_NONE);
		if (error != ENOBUFS)
			break;

		error = fwload_wait_for_number(controller, work);
		if (error != 0)
			return error;
	}

	/* Reports why the command could not be sent. */
	if (error != 0)
		return error;

	/* Succeeded: the command is on the ring. */
	return 0;
}

/*
 * Services the rings and waits briefly for a sequence number to come free.
 *
 * Numbers held for a command nobody waits for come free when their answer
 * arrives or when the firmware limit passes; the start's deadline bounds
 * the wait.
 */
static int
fwload_wait_for_number(
	struct mt792x_controller *controller,
	struct fwload_work *work)
{
	uint64_t now;

	/* Gives up when the start's deadline has passed. */
	now = clock_ticks();
	if (now >= work->deadline)
		return ETIMEDOUT;

	/* Lets the rings deliver the answers that free numbers, then waits a little. */
	(void)drv_mt792x_txrx_poll(controller, FWLOAD_POLL_BUDGET);
	kern_usleep_range(FWLOAD_RETRY_SLEEP_MIN_US, FWLOAD_RETRY_SLEEP_MAX_US);

	/* Succeeded: the caller tries again. */
	return 0;
}

/* Logs the radio's bands, streams, width and the MAC address with its tail hidden. */
static void
fwload_log_nic(
	struct fwload_work *work)
{
	char bands[16];
	char address[24];
	size_t position;

	/* Lists the bands the radio has. */
	position = 0U;
	bands[0] = '\0';
	if (work->nic.has_2ghz != 0U)
		fwload_append(bands, sizeof(bands), &position, "2g");
	if (work->nic.has_5ghz != 0U)
		fwload_append(bands, sizeof(bands), &position, "5g");
	if (work->nic.has_6ghz != 0U)
		fwload_append(bands, sizeof(bands), &position, "6g");
	if (position == 0U)
		fwload_append(bands, sizeof(bands), &position, "none");

	/* Shows the first three bytes of the MAC address; the rest stays private. */
	if (work->nic.has_mac_address != 0U) {
		kern_snprintf(address, sizeof(address), "%02x:%02x:%02x:**:**:**",
			      (unsigned)work->nic.mac_address[0],
			      (unsigned)work->nic.mac_address[1],
			      (unsigned)work->nic.mac_address[2]);
	} else {
		kern_snprintf(address, sizeof(address), "none");
	}

	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s radio bands %s streams %ux%u 160mhz %u mac %s\n",
		work->name, bands, (unsigned)work->nic.tx_streams,
		(unsigned)work->nic.rx_streams, (unsigned)work->nic.has_160mhz, address);
}

/* Logs the raw maximum bandwidth byte of the PHY element of the capability answer. */
static void
fwload_log_phy(
	struct fwload_work *work,
	size_t length)
{
	uint32_t type;
	uint32_t element_length;
	size_t position;
	unsigned count;
	unsigned index;

	/* Refuses an answer shorter than its header. */
	if (length < FWLOAD_NIC_HEADER_BYTES)
		return;

	count = (unsigned)work->answer[0] | ((unsigned)work->answer[1] << 8);
	position = FWLOAD_NIC_HEADER_BYTES;

	/* Walks the elements for the PHY one. */
	for (index = 0U;
	     index < count;
	     index++) {
		if (length - position < FWLOAD_NIC_ELEMENT_HEADER_BYTES)
			return;

		type = (uint32_t)work->answer[position] |
		       ((uint32_t)work->answer[position + 1U] << 8) |
		       ((uint32_t)work->answer[position + 2U] << 16) |
		       ((uint32_t)work->answer[position + 3U] << 24);
		element_length = (uint32_t)work->answer[position + 4U] |
				 ((uint32_t)work->answer[position + 5U] << 8) |
				 ((uint32_t)work->answer[position + 6U] << 16) |
				 ((uint32_t)work->answer[position + 7U] << 24);
		position += FWLOAD_NIC_ELEMENT_HEADER_BYTES;

		if (element_length > length - position)
			return;

		/* Logs the byte that says how wide a channel the radio takes. */
		if (type == FWLOAD_NIC_ELEMENT_PHY && element_length > FWLOAD_NIC_PHY_MAX_BANDWIDTH) {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"mt792x: %s radio phy max_bw raw %u\n", work->name,
				(unsigned)work->answer[position + FWLOAD_NIC_PHY_MAX_BANDWIDTH]);
			return;
		}

		position += element_length;
	}
}

/*
 * Logs the raw maximum bandwidth byte of the PHY element of a connac3
 * capability answer.
 *
 * The elements are a 16-bit tag, a 16-bit length that counts those 4 bytes,
 * and the data; the PHY element's data holds the bandwidth byte at offset 3.
 */
static void
fwload_log_phy3(
	struct fwload_work *work,
	size_t length)
{
	unsigned element_length;
	unsigned type;
	size_t position;
	unsigned count;
	unsigned index;

	/* Refuses an answer shorter than its header. */
	if (length < FWLOAD_NIC_HEADER_BYTES)
		return;

	count = (unsigned)work->answer[0] | ((unsigned)work->answer[1] << 8);
	position = FWLOAD_NIC_HEADER_BYTES;

	/* Walks the elements for the PHY one. */
	for (index = 0U;
	     index < count;
	     index++) {
		if (length - position < FWLOAD_NIC3_ELEMENT_HEADER_BYTES)
			return;

		type = (unsigned)work->answer[position] | ((unsigned)work->answer[position + 1U] << 8);
		element_length = (unsigned)work->answer[position + 2U] | ((unsigned)work->answer[position + 3U] << 8);

		/* An element shorter than its header or past the answer ends the walk. */
		if (element_length < FWLOAD_NIC3_ELEMENT_HEADER_BYTES)
			return;
		if (element_length > length - position)
			return;

		/* Logs the byte that says how wide a channel the radio takes. */
		if (type == FWLOAD_NIC_ELEMENT_PHY && element_length > FWLOAD_NIC3_ELEMENT_HEADER_BYTES + FWLOAD_NIC_PHY_MAX_BANDWIDTH) {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"mt792x: %s radio phy max_bw raw %u\n", work->name,
				(unsigned)work->answer[position + FWLOAD_NIC3_ELEMENT_HEADER_BYTES + FWLOAD_NIC_PHY_MAX_BANDWIDTH]);
			return;
		}

		position += element_length;
	}
}

/* Appends one word to a comma separated list. */
static void
fwload_append(
	char *buffer,
	size_t capacity,
	size_t *position,
	const char *text)
{
	size_t used;
	int written;

	used = *position;

	/* Separates the word from the one before it. */
	if (used != 0U) {
		written = kern_snprintf(buffer + used, capacity - used, ",%s", text);
	} else {
		written = kern_snprintf(buffer, capacity, "%s", text);
	}

	/* Keeps the list as it was when the word did not fit. */
	if (written < 0 || (size_t)written >= capacity - used) {
		buffer[used] = '\0';
		return;
	}

	*position = used + (size_t)written;
}

/*
 * Stops the chip after a failed start: transport halted, DMA disabled,
 * subsystem reset, chip given back to the firmware.
 */
static void
fwload_cleanup(
	struct mt792x_controller *controller)
{
	/* Stops sending commands to a firmware that is going away. */
	drv_mt792x_mcuq_halt(controller);

	/* Stops the DMA, resets the subsystem and gives the chip back; the callees log their failures. */
	(void)drv_mt792x_dma_disable(controller, 1);
	(void)drv_mt792x_wfsys_reset(controller);
	(void)drv_mt792x_firmware_own(controller);
}

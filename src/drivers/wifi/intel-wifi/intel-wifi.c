/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi firmware and descriptor core.
 *
 * Parses the pinned firmware files (the unified image and its PNVM, or the
 * split image of the 8000 and 9000 families with its initialization and
 * runtime images) and encodes the second-generation descriptors and the boot
 * context the device reads.
 */

#include "intel-wifi-internal.h"
#include <drivers/kapi/kcrt.h>

/*
 * The record types of the firmware file and of the PNVM file.
 *
 * What the pinned API 89 image and its PNVM contain, and what the loaders in
 * this file do with each type:
 * - RUNTIME_SECTION (19) and INIT_SECTION (20) hold the sections of the
 *   runtime and the initialization image.  Each body is a 32-bit device
 *   destination followed by the section bytes; the two mark destinations of
 *   intel-wifi-internal.h split a list into the groups of the two CPUs and
 *   the paged group.  A unified image (AX200 and later) has no
 *   initialization image and selects its initialization stage inside the
 *   runtime image with the stage-select command (intel-wifi-init.h); its
 *   runtime list has one mark of each kind.  A split image (8000 and 9000
 *   families) starts the initialization image first; its lists may end with
 *   a further CPU mark, and the 9000 initialization image has no mark at
 *   all.  The same type 19 carries the sections of the PNVM file.
 * - WAKE_SECTION (21) holds the wake-on-WLAN image, which the driver counts
 *   against the section limit but never loads.
 * - CALIBRATION_DEFAULTS (22) names, for one image (0 runtime, 1
 *   initialization, 2 wake-on-WLAN), the calibrations it runs at its start
 *   and on events, as two masks; the split images' initialization flow sends
 *   them.  PAGED_SIZE (32) is the size of the paged memory the runtime image
 *   asks for.
 * - RADIO_PROFILE (23), CPU_COUNT (27), IMAGE_VERSION (36) and
 *   COMMAND_VERSION_TABLE (48) are required and may appear only once; an
 *   image without one of them is refused.  LOADER_IMAGE (52) may appear once
 *   and only the AX210 generation's images have it; the DMA preparation of
 *   that generation refuses an image without it.  CPU_COUNT must be 1 or 2
 *   and is 2 on every image the driver knows.  INTERFACE_FLAGS (29) and
 *   FEATURE_FLAGS (30) each carry an index and a word of capability bits (4
 *   and 5 words); a repeated index adds its bits, as the 9000 images repeat
 *   one; the runtime code tests single bits of them (intel-wifi-runtime.h).
 *   IMAGE_VERSION is three words: the API (36, 46, 77 or 89), minor and
 *   serial; the loader checks them against the accepted file's.  LOADER_IMAGE
 *   is the 13944-byte image loader that the device runs first from the
 *   address in the loader image register.  COMMAND_VERSION_TABLE holds
 *   four-byte entries (217 in the API 89 image, at most 256), and is the only
 *   source of the layout version of each command.
 * - PNVM_BOARD (64), PNVM_REVISION (62) and HARDWARE_KIND (58) frame the
 *   boards of the PNVM file.  A board starts with its 12-byte signature; the
 *   revision word, the 4-byte hardware-kind records (MAC type and radio kind,
 *   16 bits each) and the sections that follow belong to it until the next
 *   signature.  The pinned file holds 4 boards with 8 hardware-kind records
 *   and 8 sections between them.
 * - PNVM_PAYLOAD (74) holds the PNVM record stream of the image, in the form
 *   of a PNVM file's records (the Bz and Sc families keep their platform data
 *   there).  The first one is recorded by its offset and length in the
 *   manifest; a second one is skipped.  Type 0, SEQUENCER_BINARY_VERSION
 *   (72), BIOS_TABLE (73) and the two limits 0x103 and 0x104 are skipped.
 * - Every other listed type is recognised and skipped.  An unknown type
 *   makes the loader refuse the image, so an image that grew a record the
 *   driver has never seen is not booted with a guessed meaning.
 * - TRACE_RANGE_FIRST to TRACE_RANGE_LAST is the block of debug
 *   configuration records (0x1000005 to 0x100000a).  0x1000000 to 0x1000004,
 *   0x100000b, 0x100000c, 65, 69, 0x101 and 1092 are further types that
 *   iwifi_ignored_firmware_tlv() skips by number.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/fw/file.h
 * (enum iwl_ucode_tlv_type) and OpenBSD 0f464d413c50 sys/dev/pci/if_iwxreg.h
 * (IWX_UCODE_TLV_*, which also names types 35, 53 and 59).
 * Values referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/file.h
 * (IWL_UCODE_TLV_FSEQ_BIN_VERSION, IWL_UCODE_TLV_CMD_BIOS_TABLE,
 * IWL_UCODE_TLV_PNVM_DATA, IWL_UCODE_TLV_FW_NUM_MCAST_KEY_ENTRIES and
 * IWL_UCODE_TLV_FW_NAN_MAX_CHAN_SWITCH_TIME).
 */
enum {
	IWIFI_RECORD_PROBE_LIMIT = 6,
	IWIFI_RECORD_PAN_SUPPORT = 7,
	IWIFI_RECORD_OLD_FLAGS = 18,
	IWIFI_RECORD_RUNTIME_SECTION = 19,
	IWIFI_RECORD_INIT_SECTION = 20,
	IWIFI_RECORD_WAKE_SECTION = 21,
	IWIFI_RECORD_CALIBRATION_DEFAULTS = 22,
	IWIFI_RECORD_RADIO_PROFILE = 23,
	IWIFI_RECORD_CPU_COUNT = 27,
	IWIFI_RECORD_CIPHER_SCHEMES = 28,
	IWIFI_RECORD_INTERFACE_FLAGS = 29,
	IWIFI_RECORD_FEATURE_FLAGS = 30,
	IWIFI_RECORD_SCAN_CHANNEL_LIMIT = 31,
	IWIFI_RECORD_PAGED_SIZE = 32,
	IWIFI_RECORD_SNIFFER_SECTION = 34,
	IWIFI_RECORD_SDIO_DMA_ADDRESS = 35,
	IWIFI_RECORD_IMAGE_VERSION = 36,
	IWIFI_RECORD_TRACE_DESTINATION = 38,
	IWIFI_RECORD_TRACE_SETUP = 39,
	IWIFI_RECORD_TRACE_TRIGGER = 40,
	IWIFI_RECORD_COMMAND_VERSION_TABLE = 48,
	IWIFI_RECORD_BACKGROUND_SCAN_LIMITS = 50,
	IWIFI_RECORD_MEMORY_SEGMENTS = 51,
	IWIFI_RECORD_LOADER_IMAGE = 52,
	IWIFI_RECORD_FMAC_INTERFACE = 53,
	IWIFI_RECORD_UPPER_CPU_TRACE_ADDRESSES = 54,
	IWIFI_RECORD_LOWER_CPU_TRACE_ADDRESSES = 55,
	IWIFI_RECORD_RECOVERY_BUFFER = 57,
	IWIFI_RECORD_HARDWARE_KIND = 58,
	IWIFI_RECORD_FMAC_RECOVERY_BUFFER = 59,
	IWIFI_RECORD_SEQUENCER_REVISION = 60,
	IWIFI_RECORD_RADIO_INTEGRATION_REVISION = 61,
	IWIFI_RECORD_PNVM_REVISION = 62,
	IWIFI_RECORD_PNVM_BOARD = 64,
	IWIFI_RECORD_SECTION_TABLE_ADDRESS = 66,
	IWIFI_RECORD_SUSPEND_KEY_ADDRESS = 67,
	IWIFI_RECORD_PROGRAM_COUNTER_ADDRESS = 68,
	IWIFI_RECORD_SEQUENCER_BINARY_VERSION = 72,
	IWIFI_RECORD_BIOS_TABLE = 73,
	IWIFI_RECORD_PNVM_PAYLOAD = 74,
	IWIFI_RECORD_STATION_LIMIT = 0x100,
	IWIFI_RECORD_BEACON_LIMIT = 0x102,
	IWIFI_RECORD_MULTICAST_KEY_LIMIT = 0x103,
	IWIFI_RECORD_NAN_SWITCH_TIME = 0x104,
	IWIFI_RECORD_TRACE_RANGE_FIRST = 0x1000005,
	IWIFI_RECORD_TRACE_RANGE_LAST = 0x100000a
};

static uint16_t iwifi_get_le16(const uint8_t *bytes);
static uint32_t iwifi_get_le32(const uint8_t *bytes);
static void iwifi_put_le16(uint8_t *bytes, uint16_t value);
static void iwifi_put_le32(uint8_t *bytes, uint32_t value);
static void iwifi_put_le64(uint8_t *bytes, uint64_t value);
static int iwifi_tlv_span(uint32_t value, size_t remaining, size_t *span);
static int iwifi_section_record(struct intel_wifi_section *list, size_t *count, const uint8_t *data, uint32_t tlv_length, size_t offset);
static size_t iwifi_mark_count(const struct intel_wifi_section *list, size_t count, uint32_t mark, size_t *first);
static int iwifi_unified_marks_valid(const uint8_t *bytes, const struct intel_wifi_section *list, size_t count);
static int iwifi_ignored_firmware_tlv(uint32_t type);
static int iwifi_pnvm_finish(const struct intel_wifi_pnvm_manifest *candidate, int active, int version_seen, int hardware_match, uint16_t mac_type, uint16_t rf_id, struct intel_wifi_pnvm_manifest *manifest);

/*
 * Reports whether a MAC type is So or SoF: 1 when it is, 0 when not.
 */
int
drv_intel_wifi_mac_type_supported(
	uint16_t mac_type)
{
	/* Rejects any other MAC. */
	if (mac_type != INTEL_WIFI_SILICON_SO &&
	    mac_type != INTEL_WIFI_SILICON_SOF) {
		return 0;
	}

	/* The MAC is supported. */
	return 1;
}

/*
 * Parses a firmware file into *manifest: its version, API and radio profile,
 * the loader image, the command-version table, the sections of its runtime
 * and initialization images, the calibration triggers and the paging size.
 *
 * The parser checks the file's structure, not its identity: the loader
 * accepts only files of the table of accepted files, and checks the version
 * the manifest reports against the table's (intel-wifi-firmware.c).
 */
int
drv_intel_wifi_firmware_parse(
	const uint8_t *bytes,
	size_t length,
	struct intel_wifi_firmware_manifest *manifest)
{
	uint32_t api_index;
	uint32_t capability_index;
	uint32_t image;
	uint32_t channels;
	uint32_t word;
	uint32_t magic;
	int ignored;
	uint32_t type;
	uint32_t tlv_length;
	const uint8_t *data;
	int result;
	struct intel_wifi_firmware_manifest parsed;
	size_t offset;
	size_t span;
	size_t cpu_separator;
	size_t paging_separator;
	size_t cpu_marks;
	size_t paging_marks;
	uint32_t seen = 0;

	/* Refuses missing arguments. */
	if (bytes == NULL || manifest == NULL)
		return INTEL_WIFI_INVALID;

	/* Refuses a file shorter than its header. */
	if (length < INTEL_WIFI_FIRMWARE_FILE_HEADER_SIZE)
		return INTEL_WIFI_TRUNCATED;

	/* Refuses a header without the zero word and the magic. */
	word = iwifi_get_le32(bytes);
	magic = iwifi_get_le32(bytes + 4U);
	if (word != 0U || magic != INTEL_WIFI_FIRMWARE_FILE_MAGIC)
		return INTEL_WIFI_INVALID;

	/* Takes the header's version and build. */
	kern_memset(&parsed, 0, sizeof(parsed));
	parsed.header_version = iwifi_get_le32(bytes + 72U);
	parsed.build = iwifi_get_le32(bytes + 76U);
	offset = INTEL_WIFI_FIRMWARE_FILE_HEADER_SIZE;

	/* Parses the records one after another. */
	while (offset < length) {
		/* Refuses a record header cut short. */
		if (length - offset < INTEL_WIFI_FIRMWARE_RECORD_HEADER_SIZE)
			return INTEL_WIFI_TRUNCATED;
		type = iwifi_get_le32(bytes + offset);
		tlv_length = iwifi_get_le32(bytes + offset + 4U);
		offset += INTEL_WIFI_FIRMWARE_RECORD_HEADER_SIZE;

		/* Refuses a record body beyond the file. */
		result = iwifi_tlv_span(tlv_length, length - offset, &span);
		if (result != INTEL_WIFI_SUCCESS)
			return result;
		data = bytes + offset;

		/* Takes the record by its type. */
		switch (type) {
		case IWIFI_RECORD_RUNTIME_SECTION:
			/* Records a section or a mark of the runtime image. */
			result = iwifi_section_record(parsed.runtime,
						      &parsed.runtime_count,
						      data, tlv_length, offset);
			if (result != INTEL_WIFI_SUCCESS)
				return result;
			break;
		case IWIFI_RECORD_INIT_SECTION:
			/* Records a section or a mark of the initialization image. */
			result = iwifi_section_record(parsed.init,
						      &parsed.init_count,
						      data, tlv_length, offset);
			if (result != INTEL_WIFI_SUCCESS)
				return result;
			break;
		case IWIFI_RECORD_WAKE_SECTION:
			/* Refuses a section without its destination. */
			if (tlv_length < 4U)
				return INTEL_WIFI_INVALID;

			/* Counts the section against the limit. */
			if (parsed.wowlan_count >= INTEL_WIFI_FIRMWARE_SECTION_LIMIT)
				return INTEL_WIFI_OVERFLOW;
			parsed.wowlan_count++;
			break;
		case IWIFI_RECORD_CALIBRATION_DEFAULTS:
			/* Refuses a record of another length. */
			if (tlv_length != 12U)
				return INTEL_WIFI_INVALID;

			/* Refuses an image the file cannot carry. */
			image = iwifi_get_le32(data);
			if (image >= INTEL_WIFI_FIRMWARE_IMAGE_COUNT)
				return INTEL_WIFI_INVALID;

			/* Refuses a second record of the same image. */
			if (parsed.calibration[image].present)
				return INTEL_WIFI_DUPLICATE;
			parsed.calibration[image].flow_trigger =
				iwifi_get_le32(data + 4U);
			parsed.calibration[image].event_trigger =
				iwifi_get_le32(data + 8U);
			parsed.calibration[image].present = 1U;
			break;
		case IWIFI_RECORD_RADIO_PROFILE:
			/* Refuses a second radio profile. */
			if ((seen & 1U) != 0U)
				return INTEL_WIFI_DUPLICATE;

			/* Refuses a profile of another length. */
			if (tlv_length != 4U)
				return INTEL_WIFI_INVALID;
			seen |= 1U;
			parsed.radio_profile = iwifi_get_le32(data);
			break;
		case IWIFI_RECORD_CPU_COUNT:
			/* Refuses a second CPU count. */
			if ((seen & 2U) != 0U)
				return INTEL_WIFI_DUPLICATE;

			/* Refuses a count of another length. */
			if (tlv_length != 4U)
				return INTEL_WIFI_INVALID;
			seen |= 2U;
			parsed.cpu_count = iwifi_get_le32(data);

			/* Refuses a count other than 1 or 2. */
			if (parsed.cpu_count == 0U || parsed.cpu_count > 2U)
				return INTEL_WIFI_INVALID;
			break;
		case IWIFI_RECORD_INTERFACE_FLAGS:
			/* Refuses flags of another length. */
			if (tlv_length != 8U)
				return INTEL_WIFI_INVALID;

			/* Refuses an index beyond the four words. */
			api_index = iwifi_get_le32(data);
			if (api_index >= 4U)
				return INTEL_WIFI_OVERFLOW;

			/* Adds the bits; a word may repeat (9000 images). */
			parsed.api_changes[api_index] |=
				iwifi_get_le32(data + 4U);
			break;
		case IWIFI_RECORD_FEATURE_FLAGS:
			/* Refuses flags of another length. */
			if (tlv_length != 8U)
				return INTEL_WIFI_INVALID;

			/* Refuses an index beyond the five words. */
			capability_index = iwifi_get_le32(data);
			if (capability_index >= 5U)
				return INTEL_WIFI_OVERFLOW;

			/* Adds the bits; a word may repeat (9000 images). */
			parsed.capabilities[capability_index] |=
				iwifi_get_le32(data + 4U);
			break;
		case IWIFI_RECORD_SCAN_CHANNEL_LIMIT:
			/* Refuses a count of another length. */
			if (tlv_length != 4U)
				return INTEL_WIFI_INVALID;

			/* Refuses a scan without channels. */
			channels = iwifi_get_le32(data);
			if (channels == 0U)
				return INTEL_WIFI_INVALID;

			/* A count may repeat (9000 images), but not change. */
			if ((seen & 64U) != 0U &&
			    channels != parsed.scan_channels) {
				return INTEL_WIFI_DUPLICATE;
			}
			seen |= 64U;
			parsed.scan_channels = channels;
			break;
		case IWIFI_RECORD_PAGED_SIZE:
			/* Refuses a second paging size. */
			if ((seen & 32U) != 0U)
				return INTEL_WIFI_DUPLICATE;

			/* Refuses a size of another length. */
			if (tlv_length != 4U)
				return INTEL_WIFI_INVALID;
			seen |= 32U;
			parsed.paging_size = iwifi_get_le32(data);
			break;
		case IWIFI_RECORD_IMAGE_VERSION:
			/* Refuses a second version. */
			if ((seen & 4U) != 0U)
				return INTEL_WIFI_DUPLICATE;

			/* Refuses a version of another length. */
			if (tlv_length != 12U)
				return INTEL_WIFI_INVALID;
			seen |= 4U;
			parsed.api_major = iwifi_get_le32(data);
			parsed.api_minor = iwifi_get_le32(data + 4U);
			parsed.api_serial = iwifi_get_le32(data + 8U);
			break;
		case IWIFI_RECORD_LOADER_IMAGE:
			/* Refuses a second loader image. */
			if ((seen & 8U) != 0U)
				return INTEL_WIFI_DUPLICATE;

			/* Refuses an empty loader image. */
			if (tlv_length == 0U)
				return INTEL_WIFI_INVALID;
			seen |= 8U;
			parsed.iml_offset = offset;
			parsed.iml_length = tlv_length;
			break;
		case IWIFI_RECORD_COMMAND_VERSION_TABLE:
			/* Refuses a second table. */
			if ((seen & 16U) != 0U)
				return INTEL_WIFI_DUPLICATE;

			/* Refuses an empty table and one of partial entries. */
			if (tlv_length == 0U || (tlv_length & 3U) != 0U)
				return INTEL_WIFI_INVALID;

			/* Refuses a table beyond the limit. */
			if (tlv_length > INTEL_WIFI_FIRMWARE_COMMAND_TABLE_LIMIT)
				return INTEL_WIFI_OVERFLOW;
			seen |= 16U;
			parsed.command_versions_offset = offset;
			parsed.command_versions_length = tlv_length;
			break;
		case IWIFI_RECORD_PNVM_PAYLOAD:
			/*
			 * Records where the first PNVM payload lies; a later
			 * one is skipped.
			 */
			if ((seen & 128U) == 0U) {
				seen |= 128U;
				parsed.pnvm_payload_offset = offset;
				parsed.pnvm_payload_length = tlv_length;
			}
			break;
		default:
			/* Refuses a type that is not known to be skippable. */
			ignored = iwifi_ignored_firmware_tlv(type);
			if (!ignored)
				return INTEL_WIFI_UNSUPPORTED;
			break;
		}

		/* Moves to the next record. */
		offset += span;
	}

	/*
	 * Refuses an image without its radio profile, CPU count, version,
	 * command table or runtime sections.
	 */
	if ((seen & 23U) != 23U || parsed.runtime_count == 0U)
		return INTEL_WIFI_MISSING;

	/*
	 * A split image: both images must hold a section; the family's loader
	 * reads the groups from the marks.
	 */
	if (parsed.init_count != 0U) {
		cpu_marks = iwifi_mark_count(parsed.init, parsed.init_count,
					     INTEL_WIFI_UPPER_CPU_IMAGE_MARK,
					     &cpu_separator);
		paging_marks = iwifi_mark_count(parsed.init, parsed.init_count,
						INTEL_WIFI_PAGED_IMAGE_MARK,
						&paging_separator);
		if (cpu_marks + paging_marks >= parsed.init_count)
			return INTEL_WIFI_MISSING;
		cpu_marks = iwifi_mark_count(parsed.runtime,
					     parsed.runtime_count,
					     INTEL_WIFI_UPPER_CPU_IMAGE_MARK,
					     &cpu_separator);
		paging_marks = iwifi_mark_count(parsed.runtime,
						parsed.runtime_count,
						INTEL_WIFI_PAGED_IMAGE_MARK,
						&paging_separator);
		if (cpu_marks + paging_marks >= parsed.runtime_count)
			return INTEL_WIFI_MISSING;

		/* Succeeded: reports the split image's manifest. */
		*manifest = parsed;
		return INTEL_WIFI_SUCCESS;
	}

	/* A unified image has exactly one mark of each kind. */
	cpu_marks = iwifi_mark_count(parsed.runtime, parsed.runtime_count,
				     INTEL_WIFI_UPPER_CPU_IMAGE_MARK,
				     &cpu_separator);
	paging_marks = iwifi_mark_count(parsed.runtime, parsed.runtime_count,
					INTEL_WIFI_PAGED_IMAGE_MARK,
					&paging_separator);
	if (cpu_marks > 1U || paging_marks > 1U)
		return INTEL_WIFI_DUPLICATE;
	if (cpu_marks == 0U || paging_marks == 0U)
		return INTEL_WIFI_MISSING;

	/* Refuses a unified image's mark that is not a mark and a zero word. */
	result = iwifi_unified_marks_valid(bytes, parsed.runtime,
					   parsed.runtime_count);
	if (result != INTEL_WIFI_SUCCESS)
		return result;

	/* Refuses an image with an empty section group. */
	if (cpu_separator == 0U ||
	    paging_separator <= cpu_separator + 1U ||
	    paging_separator + 1U >= parsed.runtime_count) {
		return INTEL_WIFI_MISSING;
	}

	/* Succeeded: counts the section groups and reports the manifest. */
	parsed.lmac_count = cpu_separator;
	parsed.umac_count = paging_separator - cpu_separator - 1U;
	parsed.paging_count = parsed.runtime_count - paging_separator - 1U;
	*manifest = parsed;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Records one section record of an image in list: a section (a destination
 * and its bytes) or a mark (a mark destination and a zero word).
 */
static int
iwifi_section_record(
	struct intel_wifi_section *list,
	size_t *count,
	const uint8_t *data,
	uint32_t tlv_length,
	size_t offset)
{
	struct intel_wifi_section *section;
	uint32_t destination;
	int mark;

	/* Refuses a section without its destination. */
	if (tlv_length < 4U)
		return INTEL_WIFI_INVALID;

	/* Refuses a section beyond the limit. */
	if (*count >= INTEL_WIFI_FIRMWARE_SECTION_LIMIT)
		return INTEL_WIFI_OVERFLOW;
	destination = iwifi_get_le32(data);

	/*
	 * A mark destination separates the section groups.  What follows it
	 * differs between the families (the unified images' check is in the
	 * parser); a mark has no bytes to load.
	 */
	mark = 0;
	if (destination == INTEL_WIFI_UPPER_CPU_IMAGE_MARK ||
	    destination == INTEL_WIFI_PAGED_IMAGE_MARK) {
		mark = 1;
	} else if (tlv_length == 4U) {
		/* Refuses an empty section. */
		return INTEL_WIFI_INVALID;
	}

	/* Records the section; a mark has no bytes. */
	section = &list[(*count)++];
	section->destination = destination;
	section->file_offset = offset + 4U;
	if (mark)
		section->length = 0U;
	else
		section->length = (size_t)tlv_length - 4U;

	/* Succeeded. */
	return INTEL_WIFI_SUCCESS;
}

/*
 * Checks that every mark of a unified image's list is exactly the mark word
 * and a zero word, as in every unified image the driver knows.  The record's
 * length word lies 8 bytes before the mark word.
 */
static int
iwifi_unified_marks_valid(
	const uint8_t *bytes,
	const struct intel_wifi_section *list,
	size_t count)
{
	size_t index;
	size_t body;
	uint32_t tlv_length;
	uint32_t word;

	/* Walks the marks. */
	for (index = 0U; index < count; index++) {
		if (list[index].destination != INTEL_WIFI_UPPER_CPU_IMAGE_MARK &&
		    list[index].destination != INTEL_WIFI_PAGED_IMAGE_MARK) {
			continue;
		}

		/* Refuses a mark of another length. */
		body = list[index].file_offset - 4U;
		tlv_length = iwifi_get_le32(bytes + body - 4U);
		if (tlv_length != 8U)
			return INTEL_WIFI_INVALID;

		/* Refuses a mark whose second word is set. */
		word = iwifi_get_le32(bytes + body + 4U);
		if (word != 0U)
			return INTEL_WIFI_INVALID;
	}

	/* Every mark is well formed. */
	return INTEL_WIFI_SUCCESS;
}

/*
 * Counts the marks of one kind in a section list, and reports where the first
 * one is (SIZE_MAX when there is none).
 */
static size_t
iwifi_mark_count(
	const struct intel_wifi_section *list,
	size_t count,
	uint32_t mark,
	size_t *first)
{
	size_t index;
	size_t found;

	/* Walks the list. */
	found = 0U;
	*first = SIZE_MAX;
	for (index = 0U; index < count; index++) {
		if (list[index].destination != mark)
			continue;
		if (found == 0U)
			*first = index;
		found++;
	}

	/* The number of marks. */
	return found;
}

/*
 * Reports whether two board signatures are equal: 1 when they are, 0 when
 * not.
 */
int
drv_intel_wifi_sku_equal(
	const struct intel_wifi_board_signature *left,
	const struct intel_wifi_board_signature *right)
{
	/* Rejects missing signatures. */
	if (left == NULL || right == NULL)
		return 0;

	/* Rejects a differing word. */
	if (left->data[0] != right->data[0] ||
	    left->data[1] != right->data[1] ||
	    left->data[2] != right->data[2]) {
		return 0;
	}

	/* The signatures are equal. */
	return 1;
}

/*
 * Selects the PNVM data of the board sku names and checks that it is for the
 * given MAC and radio.
 */
int
drv_intel_wifi_pnvm_select(
	const uint8_t *bytes,
	size_t length,
	const struct intel_wifi_board_signature *sku,
	uint16_t mac_type,
	uint16_t rf_id,
	struct intel_wifi_pnvm_manifest *manifest)
{
	struct intel_wifi_board_signature found;
	uint16_t found_mac;
	uint16_t found_rf;
	struct intel_wifi_section *section;
	size_t data_length;
	uint32_t destination;
	uint32_t type;
	uint32_t tlv_length;
	size_t span;
	const uint8_t *data;
	int result;
	struct intel_wifi_pnvm_manifest candidate;
	size_t offset = 0;
	int active = 0;
	int version_seen = 0;
	int hardware_match = 0;

	/* Refuses missing arguments. */
	if (bytes == NULL || sku == NULL || manifest == NULL)
		return INTEL_WIFI_INVALID;
	kern_memset(&candidate, 0, sizeof(candidate));

	/* Parses the records one after another. */
	while (offset < length) {
		/* Refuses a record header cut short. */
		if (length - offset < INTEL_WIFI_FIRMWARE_RECORD_HEADER_SIZE)
			return INTEL_WIFI_TRUNCATED;
		type = iwifi_get_le32(bytes + offset);
		tlv_length = iwifi_get_le32(bytes + offset + 4U);
		offset += INTEL_WIFI_FIRMWARE_RECORD_HEADER_SIZE;

		/* Refuses a record body beyond the file. */
		result = iwifi_tlv_span(tlv_length, length - offset, &span);
		if (result != INTEL_WIFI_SUCCESS)
			return result;
		data = bytes + offset;

		/* Takes the record by its type. */
		if (type == IWIFI_RECORD_PNVM_BOARD) {
			/* Refuses a signature of another length. */
			if (tlv_length != 12U)
				return INTEL_WIFI_INVALID;

			/* Finishes the board that was being collected. */
			if (active) {
				/* Succeeded: the board was found. */
				result = iwifi_pnvm_finish(
					&candidate, active, version_seen,
					hardware_match, mac_type, rf_id,
					manifest);
				if (result == INTEL_WIFI_SUCCESS)
					return INTEL_WIFI_SUCCESS;

				/*
				 * Reports a failure other than another radio.
				 */
				if (result != INTEL_WIFI_IDENTITY_MISMATCH)
					return result;
			}

			/* Starts the next board; collects it only for sku. */
			found.data[0] = iwifi_get_le32(data);
			found.data[1] = iwifi_get_le32(data + 4U);
			found.data[2] = iwifi_get_le32(data + 8U);
			active = drv_intel_wifi_sku_equal(&found, sku);
			version_seen = 0;
			hardware_match = 0;
			kern_memset(&candidate, 0, sizeof(candidate));
			candidate.sku = found;
		} else if (type == IWIFI_RECORD_PNVM_REVISION) {
			/* Refuses a revision without its word. */
			if (tlv_length < 4U)
				return INTEL_WIFI_INVALID;

			/* Records the revision of the collected board. */
			if (active) {
				/* Refuses a second revision. */
				if (version_seen)
					return INTEL_WIFI_DUPLICATE;
				version_seen = 1;
				candidate.version = iwifi_get_le32(data);
			}
		} else if (type == IWIFI_RECORD_HARDWARE_KIND) {
			/* Refuses a hardware kind without its two codes. */
			if (tlv_length < 4U)
				return INTEL_WIFI_INVALID;

			/* Records a hardware kind of the collected board. */
			if (active) {
				found_mac = iwifi_get_le16(data);

				/*
				 * Notes a kind that is the given MAC and radio.
				 */
				found_rf = iwifi_get_le16(data + 2U);
				if (found_mac == mac_type &&
				    found_rf == rf_id) {
					hardware_match = 1;
					candidate.mac_type = found_mac;
					candidate.rf_id = found_rf;
				}
			}
		} else if (type == IWIFI_RECORD_RUNTIME_SECTION) {
			/* Refuses a section without its destination. */
			if (tlv_length < 4U)
				return INTEL_WIFI_INVALID;

			/* Records a section of the collected board. */
			destination = iwifi_get_le32(data);
			if (active &&
			    destination != INTEL_WIFI_PNVM_IMAGE_MARK) {
				/* Refuses an empty section. */
				data_length = (size_t)tlv_length - 4U;
				if (data_length == 0U)
					return INTEL_WIFI_INVALID;

				/* Refuses a section beyond the limit. */
				if (candidate.section_count >=
				    INTEL_WIFI_PNVM_SECTION_LIMIT) {
					return INTEL_WIFI_OVERFLOW;
				}

				/* Refuses a total length that overflows. */
				if (candidate.total_length >
				    SIZE_MAX - data_length) {
					return INTEL_WIFI_OVERFLOW;
				}

				/* Records the section. */
				section = &candidate.section
						   [candidate.section_count++];
				section->destination = destination;
				section->file_offset = offset + 4U;
				section->length = data_length;
				candidate.total_length += data_length;
			}
		} else {
			/* Refuses any other type. */
			return INTEL_WIFI_UNSUPPORTED;
		}

		/* Moves to the next record. */
		offset += span;
	}

	/* Finishes the last board. */
	result = iwifi_pnvm_finish(&candidate, active, version_seen,
				   hardware_match, mac_type, rf_id, manifest);
	if (result != INTEL_WIFI_SUCCESS)
		return result;

	/* Succeeded: *manifest holds the board's data. */
	return INTEL_WIFI_SUCCESS;
}

/*
 * Counts what a PNVM file holds: its boards, revisions, hardware kinds and
 * sections.
 *
 * A hardware kind counts as supported when it is for the So or SoF MAC and
 * the GF radio.
 */
int
drv_intel_wifi_pnvm_inspect(
	const uint8_t *bytes,
	size_t length,
	struct intel_wifi_pnvm_inventory *inventory)
{
	int result;

	/* Counts the file for the AX211's MACs and radio. */
	result = drv_intel_wifi_pnvm_inspect_hardware(bytes,
						      length,
						      INTEL_WIFI_SILICON_SO,
						      INTEL_WIFI_SILICON_SOF,
						      INTEL_WIFI_RADIO_GF,
						      inventory);
	if (result != INTEL_WIFI_SUCCESS)
		return result;

	/* Succeeded: the counts are in *inventory. */
	return INTEL_WIFI_SUCCESS;
}

/*
 * Counts what a PNVM holds, taking a hardware record as supported for one
 * MAC (or its alternate) and radio.
 */
int
drv_intel_wifi_pnvm_inspect_hardware(
	const uint8_t *bytes,
	size_t length,
	uint16_t mac_type,
	uint16_t mac_type_alternate,
	uint16_t rf_type,
	struct intel_wifi_pnvm_inventory *inventory)
{
	uint16_t found_mac;
	uint16_t found_rf;
	size_t section_length;
	uint32_t destination;
	uint32_t type;
	uint32_t tlv_length;
	size_t span;
	const uint8_t *data;
	int supported;
	int result;
	struct intel_wifi_pnvm_inventory found;
	size_t offset = 0;

	/* Leaves no stale count behind for a caller that ignores the result. */
	if (inventory != NULL)
		kern_memset(inventory, 0, sizeof(*inventory));

	/* Refuses missing arguments and an empty stream. */
	if (bytes == NULL || inventory == NULL || length == 0U)
		return INTEL_WIFI_INVALID;
	kern_memset(&found, 0, sizeof(found));

	/* Counts the records one after another. */
	while (offset < length) {
		/* Refuses a record header cut short. */
		if (length - offset < INTEL_WIFI_FIRMWARE_RECORD_HEADER_SIZE)
			return INTEL_WIFI_TRUNCATED;
		type = iwifi_get_le32(bytes + offset);
		tlv_length = iwifi_get_le32(bytes + offset + 4U);
		offset += INTEL_WIFI_FIRMWARE_RECORD_HEADER_SIZE;

		/* Refuses a record body beyond the file. */
		result = iwifi_tlv_span(tlv_length, length - offset, &span);
		if (result != INTEL_WIFI_SUCCESS)
			return result;
		data = bytes + offset;

		/* Counts the record by its type. */
		if (type == IWIFI_RECORD_PNVM_BOARD) {
			/* Refuses a signature of another length. */
			if (tlv_length != 12U)
				return INTEL_WIFI_INVALID;
			found.sku_count++;
		} else if (type == IWIFI_RECORD_PNVM_REVISION) {
			/* Refuses a revision without its word. */
			if (tlv_length < 4U)
				return INTEL_WIFI_INVALID;
			found.version_count++;
		} else if (type == IWIFI_RECORD_HARDWARE_KIND) {
			/* Refuses a hardware kind without its two codes. */
			if (tlv_length < 4U)
				return INTEL_WIFI_INVALID;
			found_mac = iwifi_get_le16(data);
			found_rf = iwifi_get_le16(data + 2U);
			found.hardware_type_count++;

			/*
			 * Counts a kind with the board's MAC (or its alternate)
			 * and its radio.
			 */
			supported = 0;
			if (found_mac == mac_type ||
			    (mac_type_alternate != 0U &&
			     found_mac == mac_type_alternate)) {
				supported = 1;
			}
			if (supported && found_rf == rf_type)
				found.supported_hardware_type_count++;
		} else if (type == IWIFI_RECORD_RUNTIME_SECTION) {
			/* Refuses a section without its destination. */
			if (tlv_length < 4U)
				return INTEL_WIFI_INVALID;

			/* Counts a section that is not a mark. */
			destination = iwifi_get_le32(data);
			if (destination != INTEL_WIFI_PNVM_IMAGE_MARK) {
				/* Refuses an empty section. */
				section_length = (size_t)tlv_length - 4U;
				if (section_length == 0U)
					return INTEL_WIFI_INVALID;

				/* Refuses a total length that overflows. */
				if (found.total_section_length >
				    SIZE_MAX - section_length) {
					return INTEL_WIFI_OVERFLOW;
				}

				/* Counts the section. */
				found.total_section_length += section_length;
				found.section_count++;
			}
		} else {
			/* Refuses any other type. */
			return INTEL_WIFI_UNSUPPORTED;
		}

		/* Moves to the next record. */
		offset += span;
	}

	/* Refuses a file without boards, revisions, kinds or sections. */
	if (found.sku_count == 0U ||
	    found.version_count == 0U ||
	    found.hardware_type_count == 0U ||
	    found.section_count == 0U) {
		return INTEL_WIFI_MISSING;
	}

	/* Succeeded: reports the counts. */
	*inventory = found;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Encodes the boot context as the 104 little-endian bytes the device reads.
 */
int
drv_intel_wifi_boot_context_encode(
	uint8_t output[104],
	const struct intel_wifi_boot_context *context)
{
	/* Refuses missing arguments. */
	if (output == NULL || context == NULL)
		return INTEL_WIFI_INVALID;

	/* Refuses ring size codes other than the rings' sizes. */
	if (context->command_ring_size_code !=
		    INTEL_WIFI_COMMAND_RING_CB_SIZE ||
	    context->response_ring_size_code !=
		    INTEL_WIFI_RX_RING_CB_SIZE) {
		return INTEL_WIFI_INVALID;
	}

	/* Succeeded: writes every field at its offset. */
	kern_memset(output, 0, INTEL_WIFI_BOOT_CONTEXT_SIZE);
	iwifi_put_le16(output, context->version);
	iwifi_put_le16(output + 2U, INTEL_WIFI_BOOT_CONTEXT_SIZE / 4U);
	iwifi_put_le32(output + 4U, context->config);
	iwifi_put_le64(output + 8U, context->status_page_address);
	iwifi_put_le64(output + 16U, context->completion_head_array_address);
	iwifi_put_le64(output + 24U, context->transfer_tail_array_address);
	iwifi_put_le64(output + 32U, context->completion_tail_array_address);
	iwifi_put_le64(output + 40U, context->transfer_head_array_address);
	iwifi_put_le16(output + 48U, context->completion_index_slots);
	iwifi_put_le16(output + 50U, context->transfer_index_slots);
	iwifi_put_le64(output + 52U, context->command_ring_address);
	iwifi_put_le64(output + 60U, context->response_ring_address);
	iwifi_put_le16(output + 68U, context->command_ring_size_code);
	iwifi_put_le16(output + 70U, context->response_ring_size_code);
	iwifi_put_le16(output + 72U, context->command_ring_doorbell);
	iwifi_put_le16(output + 74U, context->response_ring_doorbell);
	iwifi_put_le16(output + 76U, context->command_ring_vector);
	iwifi_put_le16(output + 78U, context->response_ring_vector);
	output[80] = context->command_entry_header_words;
	output[81] = context->command_entry_footer_words;
	output[82] = context->response_entry_header_words;
	output[83] = context->response_entry_footer_words;
	iwifi_put_le16(output + 84U, context->ring_control_flags);
	iwifi_put_le16(output + 86U, context->status_page_vector);
	iwifi_put_le64(output + 88U, context->scratch_area_address);
	iwifi_put_le32(output + 96U, context->scratch_area_size);
	return INTEL_WIFI_SUCCESS;
}

/*
 * Encodes one receive transfer descriptor: the buffer id and its address.
 */
int
drv_intel_wifi_rx_transfer_descriptor_encode(
	uint8_t output[16],
	uint16_t buffer_id,
	uint64_t address)
{
	/* Refuses a missing output. */
	if (output == NULL)
		return INTEL_WIFI_INVALID;

	/* Succeeded: writes the id and the address. */
	kern_memset(output, 0, INTEL_WIFI_RX_TRANSFER_DESCRIPTOR_SIZE);
	iwifi_put_le16(output, buffer_id);
	iwifi_put_le64(output + 8U, address);
	return INTEL_WIFI_SUCCESS;
}

/*
 * Decodes one receive completion descriptor: the buffer it filled and its
 * flags.
 */
int
drv_intel_wifi_rx_completion_descriptor_decode(
	const uint8_t input[32],
	uint16_t *buffer_id,
	uint8_t *flags)
{
	/* Refuses missing arguments. */
	if (input == NULL || buffer_id == NULL || flags == NULL)
		return INTEL_WIFI_INVALID;

	/* Succeeded: reads the id and the flags. */
	*buffer_id = iwifi_get_le16(input + 4U);
	*flags = input[6];
	return INTEL_WIFI_SUCCESS;
}

/*
 * Encodes one TFD from buffer_count transfer buffers.
 */
int
drv_intel_wifi_tfd_encode(
	uint8_t output[256],
	const struct intel_wifi_tfd_buffer *buffers,
	size_t buffer_count)
{
	size_t offset;
	size_t index;

	/* Refuses missing arguments and a buffer count out of range. */
	if (output == NULL ||
	    buffers == NULL ||
	    buffer_count == 0U ||
	    buffer_count > INTEL_WIFI_TRANSFER_DESCRIPTOR_BUFFERS) {
		return INTEL_WIFI_INVALID;
	}

	/* Writes the buffer count. */
	kern_memset(output, 0, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE);
	iwifi_put_le16(output, (uint16_t)buffer_count);

	/* Writes each buffer's length and address. */
	for (index = 0; index < buffer_count; index++) {
		offset = 2U + index * 10U;

		/* Clears the TFD and refuses an empty or oversized buffer. */
		if (buffers[index].length == 0U ||
		    buffers[index].length > INTEL_WIFI_TRANSFER_BUFFER_LENGTH_MAX) {
			drv_intel_wifi_scrub(output, INTEL_WIFI_TRANSFER_DESCRIPTOR_SIZE);

			/* Reports the failure. */
			return INTEL_WIFI_INVALID;
		}

		/* Writes the buffer. */
		iwifi_put_le16(output + offset, buffers[index].length);
		iwifi_put_le64(output + offset + 2U, buffers[index].address);
	}

	/* Succeeded. */
	return INTEL_WIFI_SUCCESS;
}

/*
 * Encodes the 4-byte narrow command header.
 */
int
drv_intel_wifi_narrow_command_encode(
	uint8_t output[4],
	uint8_t opcode,
	uint8_t flags,
	const struct intel_wifi_ring_token *token)
{
	/* Refuses missing arguments. */
	if (output == NULL || token == NULL)
		return INTEL_WIFI_INVALID;

	/* Succeeded: writes the opcode, the flags and the slot. */
	output[0] = opcode;
	output[1] = flags;
	output[2] = token->index;
	output[3] = token->queue;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Encodes the 8-byte wide command header.
 */
int
drv_intel_wifi_wide_command_encode(
	uint8_t output[8],
	const struct intel_wifi_command_id *command,
	uint16_t payload_length,
	const struct intel_wifi_ring_token *token)
{
	/* Refuses missing arguments and an oversized payload. */
	if (output == NULL ||
	    command == NULL ||
	    token == NULL ||
	    payload_length > INTEL_WIFI_MAX_COMMAND_PAYLOAD) {
		return INTEL_WIFI_INVALID;
	}

	/*
	 * Succeeded: writes the command, the slot, the length and the version.
	 */
	output[0] = command->opcode;
	output[1] = command->group;
	output[2] = token->index;
	output[3] = token->queue;
	iwifi_put_le16(output + 4U, payload_length);
	output[6] = 0;
	output[7] = command->version;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Decodes the header of one received event and locates its payload.
 */
int
drv_intel_wifi_event_decode(
	const uint8_t *bytes,
	size_t length,
	struct intel_wifi_event *event)
{
	uint32_t length_flags;
	size_t frame_length;

	/* Refuses missing arguments. */
	if (bytes == NULL || event == NULL)
		return INTEL_WIFI_INVALID;

	/* Refuses an event shorter than its header. */
	if (length < INTEL_WIFI_EVENT_HEADER_SIZE)
		return INTEL_WIFI_TRUNCATED;
	length_flags = iwifi_get_le32(bytes);

	/* Refuses a frame shorter than a command header. */
	frame_length = (size_t)(length_flags & 0x3fffU);
	if (frame_length < INTEL_WIFI_NARROW_COMMAND_HEADER_SIZE)
		return INTEL_WIFI_INVALID;

	/* Refuses a frame beyond the event. */
	if (frame_length > length - 4U)
		return INTEL_WIFI_TRUNCATED;

	/* Succeeded: describes the command, the slot and the payload. */
	kern_memset(event, 0, sizeof(*event));
	event->command.opcode = bytes[4];
	event->flags = bytes[5];
	event->index = bytes[6];
	event->queue = bytes[7];
	event->rx_queue = (uint8_t)((length_flags >> 16) & 0x3fU);
	event->payload_offset = INTEL_WIFI_EVENT_HEADER_SIZE;
	event->payload_length = frame_length - 4U;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Initializes an empty ring of a power-of-two capacity.
 */
int
drv_intel_wifi_ring_init(
	struct intel_wifi_ring *ring,
	uint8_t queue,
	uint16_t capacity)
{
	/* Refuses a missing ring and a capacity that is not a power of two. */
	if (ring == NULL ||
	    capacity == 0U ||
	    capacity > INTEL_WIFI_COMMAND_RING_SIZE ||
	    (capacity & (uint16_t)(capacity - 1U)) != 0U) {
		return INTEL_WIFI_INVALID;
	}

	/* Succeeded: the ring is empty. */
	kern_memset(ring, 0, sizeof(*ring));
	ring->capacity = capacity;
	ring->queue = queue;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Reserves the next slot of a ring.
 */
int
drv_intel_wifi_ring_reserve(
	struct intel_wifi_ring *ring,
	struct intel_wifi_ring_token *token)
{
	/* Refuses missing arguments and an uninitialized ring. */
	if (ring == NULL || token == NULL || ring->capacity == 0U)
		return INTEL_WIFI_INVALID;

	/* Refuses a full ring. */
	if (ring->used == ring->capacity)
		return INTEL_WIFI_FULL;

	/* Succeeded: reports the slot and advances the head. */
	token->queue = ring->queue;
	token->index = (uint8_t)ring->head;
	ring->head = (uint16_t)((ring->head + 1U) & (ring->capacity - 1U));
	ring->used++;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Retires the oldest slot of a ring, which token must name.
 */
int
drv_intel_wifi_ring_complete(
	struct intel_wifi_ring *ring,
	const struct intel_wifi_ring_token *token)
{
	/* Refuses missing arguments and an uninitialized ring. */
	if (ring == NULL || token == NULL || ring->capacity == 0U)
		return INTEL_WIFI_INVALID;

	/* Refuses an empty ring and a token that is not the oldest slot. */
	if (ring->used == 0U ||
	    token->queue != ring->queue ||
	    token->index != (uint8_t)ring->tail) {
		return INTEL_WIFI_STALE;
	}

	/* Succeeded: advances the tail. */
	ring->tail = (uint16_t)((ring->tail + 1U) & (ring->capacity - 1U));
	ring->used--;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Returns the number of free slots of a ring; 0 for an invalid ring.
 */
size_t
drv_intel_wifi_ring_available(
	const struct intel_wifi_ring *ring)
{
	/* An invalid ring has no free slot. */
	if (ring == NULL || ring->capacity == 0U || ring->used > ring->capacity)
		return 0;

	/* Reports the free slots. */
	return (size_t)(ring->capacity - ring->used);
}

/*
 * Clears memory through a volatile pointer, so that the clearing stays.
 */
void
drv_intel_wifi_scrub(
	void *memory,
	size_t length)
{
	volatile uint8_t *bytes = (volatile uint8_t *)memory;

	/* Nothing to clear. */
	if (memory == NULL)
		return;

	/* Clears every byte. */
	while (length-- != 0U)
		*bytes++ = 0;
}

/*
 * Copies data into a staging buffer, clearing it first.
 */
int
drv_intel_wifi_staging_set(
	struct intel_wifi_staging *staging,
	const void *data,
	size_t length)
{
	/* Refuses a missing buffer and missing data. */
	if (staging == NULL || (data == NULL && length != 0U))
		return INTEL_WIFI_INVALID;
	drv_intel_wifi_staging_clear(staging);

	/* Refuses data larger than the buffer. */
	if (length > sizeof(staging->bytes))
		return INTEL_WIFI_OVERFLOW;

	/* Succeeded: copies the data. */
	if (length != 0U)
		kern_memcpy(staging->bytes, data, length);
	staging->length = length;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Clears a staging buffer.
 */
void
drv_intel_wifi_staging_clear(
	struct intel_wifi_staging *staging)
{
	/* Nothing to clear. */
	if (staging == NULL)
		return;

	/* Clears the bytes and the length. */
	drv_intel_wifi_scrub(staging->bytes, sizeof(staging->bytes));
	staging->length = 0;
}

/* Reads a little-endian 16-bit value. */
static uint16_t
iwifi_get_le16(
	const uint8_t *bytes)
{
	/* Assembles the value from its two bytes, least significant first. */
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/* Reads a little-endian 32-bit value. */
static uint32_t
iwifi_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Stores a 16-bit value little-endian. */
static void
iwifi_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Stores a 32-bit value little-endian. */
static void
iwifi_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* Stores a 64-bit value little-endian. */
static void
iwifi_put_le64(
	uint8_t *bytes,
	uint64_t value)
{
	unsigned int index;

	/* Stores the eight bytes, least significant first. */
	for (index = 0; index < 8; index++)
		bytes[index] = (uint8_t)(value >> (index * 8));
}

/*
 * Rounds a record length up to whole words and checks that the record fits
 * in what remains of the file.
 */
static int
iwifi_tlv_span(
	uint32_t value,
	size_t remaining,
	size_t *span)
{
	size_t length = (size_t)value;

	/* Refuses a length that overflows when rounded. */
	if (length > SIZE_MAX - 3U)
		return INTEL_WIFI_OVERFLOW;

	/* Refuses a rounded length beyond the file. */
	length = (length + 3U) & ~(size_t)3U;
	if (length > remaining)
		return INTEL_WIFI_TRUNCATED;

	/* Succeeded: reports the span. */
	*span = length;
	return INTEL_WIFI_SUCCESS;
}

/*
 * Reports whether a firmware record type is one the parser skips: 1 when it
 * is, 0 when not.
 */
static int
iwifi_ignored_firmware_tlv(
	uint32_t type)
{
	/* Type 0, types 1 to 18 and the records between sections and flags. */
	if (type <= 18U ||
	    (type >= IWIFI_RECORD_WAKE_SECTION &&
	     type <= IWIFI_RECORD_CALIBRATION_DEFAULTS) ||
	    (type >= IWIFI_RECORD_CIPHER_SCHEMES &&
	     type <= IWIFI_RECORD_FEATURE_FLAGS)) {
		return 1;
	}

	/* The paging, sniffer, SDIO and trace records. */
	if (type == IWIFI_RECORD_PAGED_SIZE ||
	    type == IWIFI_RECORD_SNIFFER_SECTION ||
	    type == IWIFI_RECORD_SDIO_DMA_ADDRESS ||
	    type == IWIFI_RECORD_TRACE_DESTINATION ||
	    type == IWIFI_RECORD_TRACE_SETUP ||
	    type == IWIFI_RECORD_TRACE_TRIGGER) {
		return 1;
	}

	/* The scan-limit to trace-address and recovery to revision ranges. */
	if ((type >= IWIFI_RECORD_BACKGROUND_SCAN_LIMITS &&
	     type <= IWIFI_RECORD_LOWER_CPU_TRACE_ADDRESSES) ||
	    (type >= IWIFI_RECORD_RECOVERY_BUFFER &&
	     type <= IWIFI_RECORD_RADIO_INTEGRATION_REVISION)) {
		return 1;
	}

	/* The PNVM records and the address records 65 to 69. */
	if (type == IWIFI_RECORD_PNVM_REVISION ||
	    type == IWIFI_RECORD_PNVM_BOARD ||
	    type == 65U ||
	    (type >= IWIFI_RECORD_SECTION_TABLE_ADDRESS && type <= 69U)) {
		return 1;
	}

	/* The sequencer version and BIOS table records, 72 and 73. */
	if (type == IWIFI_RECORD_SEQUENCER_BINARY_VERSION ||
	    type == IWIFI_RECORD_BIOS_TABLE) {
		return 1;
	}

	/* The station, link, beacon, key and switch-time limits. */
	if (type == IWIFI_RECORD_STATION_LIMIT ||
	    type == 0x101U ||
	    type == IWIFI_RECORD_BEACON_LIMIT ||
	    type == IWIFI_RECORD_MULTICAST_KEY_LIMIT ||
	    type == IWIFI_RECORD_NAN_SWITCH_TIME) {
		return 1;
	}

	/* The debug configuration records. */
	if ((type >= 0x1000000U && type <= 0x1000004U) ||
	    (type >= IWIFI_RECORD_TRACE_RANGE_FIRST &&
	     type <= IWIFI_RECORD_TRACE_RANGE_LAST) ||
	    type == 0x100000bU ||
	    type == 0x100000cU) {
		return 1;
	}

	/* Type 1092. */
	if (type == 1092U)
		return 1;

	/* The type is not skipped. */
	return 0;
}

/*
 * Finishes one collected PNVM board: reports it in *manifest when it has a
 * revision, sections, and the given MAC and radio.
 */
static int
iwifi_pnvm_finish(
	const struct intel_wifi_pnvm_manifest *candidate,
	int active,
	int version_seen,
	int hardware_match,
	uint16_t mac_type,
	uint16_t rf_id,
	struct intel_wifi_pnvm_manifest *manifest)
{
	/* No board of the signature was collected. */
	if (!active)
		return INTEL_WIFI_MISSING;

	/* Refuses a board without a revision or sections. */
	if (!version_seen || candidate->section_count == 0U)
		return INTEL_WIFI_MISSING;

	/* Refuses a board for another MAC or radio. */
	if (!hardware_match ||
	    candidate->mac_type != mac_type ||
	    candidate->rf_id != rf_id) {
		return INTEL_WIFI_IDENTITY_MISMATCH;
	}

	/* Succeeded: reports the board. */
	*manifest = *candidate;
	return INTEL_WIFI_SUCCESS;
}

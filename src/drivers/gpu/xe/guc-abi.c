/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GuC firmware's interface (see guc-abi.h): reading an image's header,
 * splitting the WOPCM, laying out and building the ADS, writing and reading
 * the command transport's rings and taking its messages apart, and reading
 * the start status.
 */

#include "guc-abi.h"
#include "platform.h"

#include <uapi/errno.h>

/* The size of a page of the GuC's address space, which the ADS's parts are aligned to. */
#define XE_GUC_ABI_PAGE_BYTES		4096U

/*
 * One run of engines of platform.h that is one GuC class: its first
 * engine, how many there are, and the class.
 */
struct xe_guc_class_run {
	unsigned first;
	unsigned count;
	unsigned guc_class;
};

/* The kernel states that mean the GuC failed to start. */
static const uint8_t xe_guc_kernel_failures[] = {
	0x02U, 0x03U, 0x04U, 0x07U, 0x08U, 0x60U, 0x70U, 0x71U,
	0x73U, 0x74U, 0x75U, 0x76U
};

/* The boot ROM states that mean the GuC failed to start. */
static const uint8_t xe_guc_boot_failures[] = {
	0x13U, 0x2bU, 0x50U, 0x73U, 0x74U, 0x75U, 0x77U, 0x79U,
	0x7aU, 0x7eU
};

/*
 * The engines of platform.h by GuC class: the render engine, the nine copy
 * engines, the eight video decoders, the four video enhancement engines,
 * the four compute engines and the security engine, each numbered from its
 * physical instance 0.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (xe_engine_class_to_guc_class()).
 */
static const struct xe_guc_class_run xe_guc_class_runs[] = {
	{ XE_ENGINE_RENDER0, 1U, XE_GUC_CLASS_RENDER },
	{ XE_ENGINE_COPY0, XE_ENGINE_COPY8 - XE_ENGINE_COPY0 + 1U, XE_GUC_CLASS_COPY },
	{ XE_ENGINE_VIDEO0, XE_ENGINE_VIDEO_COUNT, XE_GUC_CLASS_VIDEO },
	{ XE_ENGINE_ENHANCE0, XE_ENGINE_ENHANCE_COUNT, XE_GUC_CLASS_ENHANCE },
	{ XE_ENGINE_COMPUTE0, XE_ENGINE_COMPUTE_COUNT, XE_GUC_CLASS_COMPUTE },
	{ XE_ENGINE_SECURITY0, 1U, XE_GUC_CLASS_SECURITY }
};

static void xe_guc_abi_ads_common(uint8_t *blob, size_t bytes, uint32_t ads_address, uint32_t private_offset, uint32_t doorbells);
static int xe_guc_abi_ads_workarounds(uint8_t *blob, uint32_t ads_address, const struct xe_ads_layout *layout, const struct xe_ads_config *config);
static int xe_guc_abi_ads_registers(uint8_t *blob, uint32_t ads_address, const struct xe_ads_layout *layout, const struct xe_ads_config *config);
static int xe_guc_abi_ads_golden(uint8_t *blob, uint32_t ads_address, const struct xe_ads_layout *layout, const struct xe_ads_config *config);
static uint64_t xe_guc_abi_page_align(uint64_t bytes);
static uint32_t xe_guc_abi_read32(const uint8_t *bytes, size_t offset);
static void xe_guc_abi_write32(uint8_t *bytes, size_t offset, uint32_t value);
static void xe_guc_abi_version(uint32_t word, unsigned *major, unsigned *minor, unsigned *patch);
static int xe_guc_abi_css_sizes(const uint8_t *image, size_t bytes, uint32_t *code_bytes, uint32_t *rsa_bytes);
static int xe_guc_abi_cpd_entry(const uint8_t *image, size_t bytes, const char *name, uint32_t *offset);

/*
 * Reads a GuC image's header and checks that the image holds what it
 * describes.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw.c
 * (parse_css_header(), guc_read_css_info()).
 */
int
drv_xe_guc_image_parse(
	const uint8_t *image,
	size_t bytes,
	struct xe_guc_image_info *info)
{
	uint32_t version;
	uint32_t kernel_info;
	int error;

	/* The header, and the code and key it describes. */
	error = xe_guc_abi_css_sizes(image, bytes, &info->code_bytes, &info->rsa_bytes);
	if (error != 0)
		return error;

	/* The release's version and the submission interface's. */
	version = xe_guc_abi_read32(image, XE_CSS_RELEASE_VERSION);
	xe_guc_abi_version(version, &info->major, &info->minor, &info->patch);
	version = xe_guc_abi_read32(image, XE_CSS_SUBMISSION_VERSION);
	xe_guc_abi_version(version, &info->interface_major, &info->interface_minor, &info->interface_patch);

	/* The private data the GuC needs, and the build type. */
	info->private_data_bytes = xe_guc_abi_read32(image, XE_CSS_PRIVATE_DATA_BYTES);
	kernel_info = xe_guc_abi_read32(image, XE_CSS_KERNEL_INFO);
	info->build_type = (kernel_info >> XE_CSS_BUILD_TYPE_SHIFT) & XE_CSS_BUILD_TYPE_MASK;

	/* A release older than the interface here describes is refused. */
	if (info->major != XE_GUC_OLDEST_MAJOR)
		return ENOTSUP;
	if (info->minor < XE_GUC_OLDEST_MINOR)
		return ENOTSUP;
	if (info->minor == XE_GUC_OLDEST_MINOR && info->patch < XE_GUC_OLDEST_PATCH)
		return ENOTSUP;

	/* Succeeded: the header describes the image. */
	return 0;
}

/*
 * Reads a HuC file's headers: the CPD directory with its manifest and the
 * CSS header of the code, or a bare CSS header.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw.c
 * (parse_headers(), parse_cpd_header(), entry_offset(),
 * parse_css_header()).
 */
int
drv_xe_huc_image_parse(
	const uint8_t *image,
	size_t bytes,
	struct xe_huc_image_info *info)
{
	uint32_t manifest;
	uint32_t css;
	uint32_t version;
	int error;

	/* A file without the directory's marker is a bare CSS image, versioned by its header. */
	if (bytes < XE_CPD_HEADER_BYTES || xe_guc_abi_read32(image, 0U) != XE_CPD_MARKER) {
		error = xe_guc_abi_css_sizes(image, bytes, &info->code_bytes, &info->rsa_bytes);
		if (error != 0)
			return error;
		version = xe_guc_abi_read32(image, XE_CSS_RELEASE_VERSION);
		xe_guc_abi_version(version, &info->major, &info->minor, &info->patch);
		info->cpd = 0U;
		info->css_offset = 0U;
		return 0;
	}

	/* The manifest names the release. */
	error = xe_guc_abi_cpd_entry(image, bytes, XE_CPD_HUC_MANIFEST, &manifest);
	if (error != 0)
		return error;
	if ((uint64_t)manifest + XE_CPD_MANIFEST_BYTES > bytes)
		return EINVAL;
	version = xe_guc_abi_read32(image, manifest + XE_CPD_MANIFEST_VERSION);
	info->major = version & 0xffffU;
	info->minor = version >> 16;
	info->patch = xe_guc_abi_read32(image, manifest + XE_CPD_MANIFEST_VERSION + 4U) & 0xffffU;

	/* The code's CSS header, which must describe the bytes after it. */
	error = xe_guc_abi_cpd_entry(image, bytes, XE_CPD_HUC_CSS, &css);
	if (error != 0)
		return error;
	error = xe_guc_abi_css_sizes(image + css, bytes - css, &info->code_bytes, &info->rsa_bytes);
	if (error != 0)
		return error;

	/* Succeeded: the code's place and size. */
	info->cpd = 1U;
	info->css_offset = css;
	return 0;
}

/*
 * Splits the WOPCM between the HuC and the GuC.
 *
 * The HuC sits at the bottom with room above it; the GuC takes the aligned
 * rest up to the part kept at the end.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wopcm.c
 * (xe_wopcm_init()).
 */
int
drv_xe_wopcm_partition(
	uint32_t wopcm_bytes,
	uint32_t guc_upload_bytes,
	uint32_t huc_upload_bytes,
	uint32_t *guc_base,
	uint32_t *guc_bytes)
{
	uint64_t base;
	int error;

	/* A WOPCM smaller than its fixed end part has no room at all. */
	if (wopcm_bytes <= XE_WOPCM_END_BYTES)
		return E2BIG;

	/* The GuC starts on an aligned boundary above the HuC and its margin. */
	base = (uint64_t)huc_upload_bytes + XE_WOPCM_ABOVE_HUC_BYTES;
	base = (base + XE_WOPCM_GUC_BASE_ALIGNMENT - 1U) & ~((uint64_t)XE_WOPCM_GUC_BASE_ALIGNMENT - 1U);
	if (base > wopcm_bytes - XE_WOPCM_END_BYTES)
		base = wopcm_bytes - XE_WOPCM_END_BYTES;

	/* The GuC takes the whole pages left below the fixed end part. */
	*guc_base = (uint32_t)base;
	*guc_bytes = (uint32_t)(wopcm_bytes - XE_WOPCM_END_BYTES - base) & XE_WOPCM_GUC_SIZE_MASK;

	/* The split must hold both images. */
	error = drv_xe_wopcm_check(wopcm_bytes, *guc_base, *guc_bytes, guc_upload_bytes, huc_upload_bytes);
	if (error != 0)
		return error;

	/* Succeeded: the GuC's base and size. */
	return 0;
}

/*
 * Checks that a GuC part of the WOPCM holds the GuC and leaves room for
 * the HuC.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_wopcm.c
 * (__check_layout()).
 */
int
drv_xe_wopcm_check(
	uint32_t wopcm_bytes,
	uint32_t guc_base,
	uint32_t guc_bytes,
	uint32_t guc_upload_bytes,
	uint32_t huc_upload_bytes)
{
	uint64_t usable;
	uint64_t needed;

	/* The GuC's part must end before the fixed end part. */
	if (wopcm_bytes <= XE_WOPCM_END_BYTES)
		return E2BIG;
	usable = (uint64_t)wopcm_bytes - XE_WOPCM_END_BYTES;
	if (guc_base >= usable)
		return E2BIG;
	if (guc_bytes > usable - guc_base)
		return E2BIG;

	/* It must hold the GuC's image, its head and its stack. */
	needed = (uint64_t)guc_upload_bytes + XE_WOPCM_GUC_HEAD_BYTES + XE_WOPCM_GUC_STACK_BYTES;
	if (guc_bytes < needed)
		return E2BIG;

	/* Below it must be the HuC's image and its margin. */
	needed = (uint64_t)huc_upload_bytes + XE_WOPCM_ABOVE_HUC_BYTES;
	if (guc_base < needed)
		return E2BIG;

	/* Succeeded: both fit. */
	return 0;
}

/*
 * Finds one key of the GuC's hardware configuration table and reads its
 * first value.
 *
 * The table is a run of entries, each a key, the number of value words
 * that follow, and the values.  An entry that runs past the table's end
 * ends the walk.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/dev/intel_hwconfig.c
 * (process_hwconfig_table(): the key, the length in words, the values).
 */
int
drv_xe_hwconfig_find(
	const uint32_t *table,
	size_t bytes,
	uint32_t key,
	uint32_t *value)
{
	size_t words;
	size_t index;
	uint32_t length;

	/* Walks the entries while a whole key and length remain. */
	words = bytes / sizeof(uint32_t);
	index = 0U;
	while (words - index >= 2U) {
		/* An entry whose values run past the end is a table cut short: nothing after it is read. */
		length = table[index + 1U];
		if (length > words - index - 2U)
			return EINVAL;

		/* The key, with at least one value, is found. */
		if (table[index] == key && length != 0U) {
			*value = table[index + 2U];
			return 0;
		}

		/* Steps over the entry's key, length and values. */
		index += 2U + length;
	}

	/* The table does not hold the key. */
	return ENOENT;
}

/*
 * Writes a minimal ADS blob, without engines.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (xe_guc_ads_populate_minimal(), guc_policies_init(),
 * guc_mapping_table_init_invalid(), guc_doorbell_init()).
 */
void
drv_xe_ads_build_minimal(
	uint8_t *blob,
	size_t bytes,
	uint32_t ads_address,
	uint32_t private_offset,
	uint32_t doorbells)
{
	/* Only the parts every ADS has: no engine, no register list, no capture list. */
	xe_guc_abi_ads_common(blob, bytes, ads_address, private_offset, doorbells);
}

/*
 * Works out where the parts of an ADS object go.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (guc_ads_regset_offset(), guc_ads_golden_lrc_offset(),
 * guc_ads_waklv_offset(), guc_ads_capture_offset(),
 * guc_ads_private_data_offset(), guc_ads_size()).
 */
int
drv_xe_ads_layout(
	unsigned engines,
	uint32_t private_data_bytes,
	struct xe_ads_layout *layout)
{
	uint64_t register_lists;
	uint64_t golden;
	uint64_t workarounds;
	uint64_t capture;
	uint64_t private_data;
	uint64_t end;

	/* The register lists follow the fixed part, with room for each engine's. */
	register_lists = XE_ADS_FIXED_BYTES;
	golden = register_lists + (uint64_t)engines * XE_ADS_REGISTERS_PER_ENGINE * XE_ADS_REGISTER_BYTES;

	/* Each later part starts on a page of its own. */
	golden = xe_guc_abi_page_align(golden);
	workarounds = xe_guc_abi_page_align(golden + XE_ADS_GOLDEN_BYTES);
	capture = xe_guc_abi_page_align(workarounds + XE_ADS_WORKAROUND_BYTES);
	private_data = xe_guc_abi_page_align(capture + XE_ADS_CAPTURE_BYTES);
	end = private_data + xe_guc_abi_page_align(private_data_bytes);

	/* The GuC's addresses into the object are 32 bits. */
	if (end > 0xffffffffU)
		return E2BIG;

	/* Records where each part begins and how large the object is. */
	layout->register_lists = (uint32_t)register_lists;
	layout->golden = (uint32_t)golden;
	layout->workarounds = (uint32_t)workarounds;
	layout->capture = (uint32_t)capture;
	layout->private_data = (uint32_t)private_data;
	layout->bytes = (uint32_t)end;

	/* Succeeded: every part has its place. */
	return 0;
}

/*
 * Sorts a GT's engines into the GuC's classes.
 */
unsigned
drv_xe_ads_engine_masks(
	uint64_t engine_mask,
	uint32_t *masks)
{
	const struct xe_guc_class_run *run;
	unsigned engines;
	unsigned index;
	unsigned instance;

	/* Starts with no engine in any class. */
	for (index = 0U; index < XE_ADS_CLASSES; index++)
		masks[index] = 0U;

	/* Each run's engines go into its class by their physical instance. */
	engines = 0U;
	for (index = 0U; index < sizeof(xe_guc_class_runs) / sizeof(xe_guc_class_runs[0]); index++) {
		/* Marks each engine of the run that the GT has. */
		run = &xe_guc_class_runs[index];
		for (instance = 0U; instance < run->count; instance++) {
			if ((engine_mask & XE_ENGINE_BIT(run->first + instance)) == 0U)
				continue;

			masks[run->guc_class] |= 1U << instance;
			engines++;
		}
	}

	/* Succeeded: the number of engines sorted. */
	return engines;
}

/*
 * Writes a full ADS blob without golden contexts.
 *
 * Each class's engines are mapped in the order of their physical
 * instances, so the GuC's logical instance n is the class's n-th engine.
 * Every capture list points at the one list without registers.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (xe_guc_ads_populate(), fill_engine_enable_masks(),
 * guc_mapping_table_init(), guc_capture_prep_lists(), guc_waklv_init(),
 * guc_waklv_enable()) and drivers/gpu/drm/xe/xe_hw_engine.c
 * (hw_engine_setup_logical_mapping()).
 */
int
drv_xe_ads_build_full(
	uint8_t *blob,
	size_t bytes,
	uint32_t ads_address,
	const struct xe_ads_layout *layout,
	const struct xe_ads_config *config)
{
	uint32_t null_list;
	unsigned guc_class;
	unsigned instance;
	unsigned logical;
	unsigned owner;
	int error;

	/* The blob must hold every part the layout places. */
	if (bytes < layout->bytes)
		return EINVAL;

	/* The parts every ADS has, with nothing mapped yet. */
	xe_guc_abi_ads_common(blob, bytes, ads_address, layout->private_data, config->doorbells);

	/* Each class's engines: the mask, and the mapping of logical to physical instances. */
	for (guc_class = 0U; guc_class < XE_ADS_CLASSES; guc_class++) {
		xe_guc_abi_write32(blob,
				   XE_ADS_SYSTEM_INFO + XE_ADS_INFO_ENGINE_MASKS + guc_class * 4U,
				   config->engine_masks[guc_class]);

		/* Gives the class's engines logical instances in the order of their physical ones. */
		logical = 0U;
		for (instance = 0U; instance < XE_ADS_INSTANCES; instance++) {
			if ((config->engine_masks[guc_class] & (1U << instance)) == 0U)
				continue;

			blob[XE_ADS_SYSTEM_INFO + XE_ADS_INFO_MAPPING + guc_class * XE_ADS_INSTANCES + logical] = (uint8_t)instance;
			logical++;
		}
	}

	/* The workarounds the GuC release knows. */
	error = xe_guc_abi_ads_workarounds(blob, ads_address, layout, config);
	if (error != 0)
		return error;

	/* The registers the GuC saves and restores around each engine's reset. */
	error = xe_guc_abi_ads_registers(blob, ads_address, layout, config);
	if (error != 0)
		return error;

	/* Where each class's golden image goes, and how large its engine state is. */
	error = xe_guc_abi_ads_golden(blob, ads_address, layout, config);
	if (error != 0)
		return error;

	/*
	 * Every capture list, of both owners and every capture class, and the
	 * global ones, is the list without registers at the start of the
	 * capture page, which the zeroed blob already holds.
	 */
	null_list = ads_address + layout->capture;
	for (owner = 0U; owner < XE_ADS_CAPTURE_OWNERS; owner++) {
		/* The owner's class and instance lists of each capture class. */
		for (guc_class = 0U; guc_class < XE_ADS_CAPTURE_CLASSES; guc_class++) {
			xe_guc_abi_write32(blob, XE_ADS_CAPTURE_CLASS + (owner * XE_ADS_CLASSES + guc_class) * 4U, null_list);
			xe_guc_abi_write32(blob, XE_ADS_CAPTURE_INSTANCE + (owner * XE_ADS_CLASSES + guc_class) * 4U, null_list);
		}

		xe_guc_abi_write32(blob, XE_ADS_CAPTURE_GLOBAL + owner * 4U, null_list);
	}

	/* Succeeded: the blob describes the GT's engines. */
	return 0;
}

/*
 * Reports where in the ADS blob a GuC class's golden image goes: the
 * classes with golden images follow each other in class order, each on
 * pages of its own.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (guc_golden_lrc_init(), guc_golden_lrc_populate()).
 */
int
drv_xe_ads_golden_offset(
	const struct xe_ads_layout *layout,
	const struct xe_ads_config *config,
	unsigned guc_class,
	uint32_t *offset)
{
	uint64_t place;
	unsigned earlier;

	/* A class without engines or without an image has no place. */
	if (guc_class >= XE_ADS_CLASSES)
		return ENOENT;
	if (config->engine_masks[guc_class] == 0U || config->golden_bytes[guc_class] == 0U)
		return ENOENT;

	/* The images of the classes before it come first. */
	place = layout->golden;
	for (earlier = 0U; earlier < guc_class; earlier++) {
		if (config->engine_masks[earlier] != 0U && config->golden_bytes[earlier] != 0U)
			place += xe_guc_abi_page_align(config->golden_bytes[earlier]);
	}

	*offset = (uint32_t)place;

	/* Succeeded: the image's offset in the blob. */
	return 0;
}

/*
 * Writes a context's registration.  A context that takes one ring has no
 * work queue.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (register_exec_queue(), __register_exec_queue()).
 */
void
drv_xe_guc_register_message(
	uint32_t *message,
	unsigned id,
	uint32_t guc_class,
	uint32_t engines,
	uint64_t descriptor)
{
	unsigned index;

	/* Starts with every word zero: no work queue. */
	for (index = 0U; index < XE_GUC_REGISTER_WORDS; index++)
		message[index] = 0U;

	/* The action, the kernel's ordinary context, its ID, class and engines, and its descriptor. */
	message[0] = XE_GUC_ACTION_REGISTER;
	message[XE_GUC_REGISTER_FLAGS] = XE_GUC_REGISTER_KERNEL;
	message[XE_GUC_REGISTER_ID] = id;
	message[XE_GUC_REGISTER_CLASS] = guc_class;
	message[XE_GUC_REGISTER_ENGINES] = engines;
	message[XE_GUC_REGISTER_DESCRIPTOR_LOW] = (uint32_t)descriptor;
	message[XE_GUC_REGISTER_DESCRIPTOR_HIGH] = (uint32_t)(descriptor >> 32);
}

/*
 * Writes a context's policies.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_submit.c
 * (init_policies(), __guc_exec_queue_policy_start_klv(),
 * __guc_exec_queue_policy_action_size()).
 */
void
drv_xe_guc_policies_message(
	uint32_t *message,
	unsigned id,
	uint32_t quantum_us,
	uint32_t preempt_timeout_us,
	uint32_t priority)
{
	/* The action and the ID, then each policy's key with a one-word length, and its value. */
	message[0] = XE_GUC_ACTION_CONTEXT_POLICIES;
	message[1] = id;
	message[2] = (XE_GUC_POLICY_PRIORITY << XE_KLV_KEY_SHIFT) | 1U;
	message[3] = priority;
	message[4] = (XE_GUC_POLICY_QUANTUM << XE_KLV_KEY_SHIFT) | 1U;
	message[5] = quantum_us;
	message[6] = (XE_GUC_POLICY_PREEMPT_TIMEOUT << XE_KLV_KEY_SHIFT) | 1U;
	message[7] = preempt_timeout_us;
	message[8] = (XE_GUC_POLICY_FREQUENCY << XE_KLV_KEY_SHIFT) | 1U;
	message[9] = 0U;
}

/*
 * Writes a TLB invalidation.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_tlb_inval.c
 * (send_tlb_inval_ggtt(), send_tlb_inval_all(), send_tlb_inval_ppgtt(),
 * MAKE_INVAL_OP()).
 */
unsigned
drv_xe_guc_tlb_message(
	uint32_t *message,
	uint32_t seqno,
	unsigned ggtt,
	uint32_t address_space,
	uint64_t start,
	uint64_t length)
{
	uint64_t end;
	uint64_t span;
	uint64_t first;
	unsigned pages_log;
	unsigned type;

	/* The action and the seqno the answer carries. */
	message[0] = XE_GUC_ACTION_TLB;
	message[1] = seqno;

	/* The GuC's GGTT translations, or every translation, take no range. */
	type = XE_GUC_TLB_EVERYTHING;
	if (ggtt != 0U)
		type = XE_GUC_TLB_GGTT;
	if (ggtt != 0U || length == 0U) {
		message[2] = type | XE_GUC_TLB_FLUSH_CACHES;
		return 3U;
	}

	/* The range grows to a power of two of at least a page, aligned to itself, that holds it. */
	end = start + length;
	span = 4096U;
	while (span < length)
		span <<= 1;

	first = start & ~(span - 1U);
	while (first + span < end) {
		span <<= 1;
		first = start & ~(span - 1U);
	}

	/* From 2 MiB on the hardware takes nothing less than 16 MiB. */
	if (span >= 0x200000U && span < 0x1000000U) {
		span = 0x1000000U;
		first = start & ~(span - 1U);
	}

	/* The span as a power of two of pages. */
	pages_log = 0U;
	while ((4096ULL << pages_log) < span)
		pages_log++;

	/* The range's operation, address space, start and size. */
	message[2] = XE_GUC_TLB_RANGE | XE_GUC_TLB_FLUSH_CACHES;
	message[3] = address_space;
	message[4] = (uint32_t)first;
	message[5] = (uint32_t)(first >> 32);
	message[6] = pages_log;

	/* The words written. */
	return 7U;
}

/*
 * Builds a ring message's header word.
 */
uint32_t
drv_xe_ct_header(
	unsigned fence,
	unsigned words)
{
	uint32_t header;

	/* The fence, the register message format and the count of the words that follow. */
	header = ((uint32_t)fence & XE_CT_FENCE_MASK) << XE_CT_FENCE_SHIFT;
	header |= (uint32_t)XE_CT_FORMAT_REGISTER << XE_CT_FORMAT_SHIFT;
	header |= (uint32_t)words & XE_CT_WORDS_MASK;

	/* The header word. */
	return header;
}

/*
 * Writes one message at a ring's tail.
 *
 * The ring keeps one word free, so a full ring and an empty one differ.  A
 * message never wraps: when it would run past the ring's end, the words up
 * to the end become empty messages (zero headers) the receiver skips.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (h2g_has_room(), h2g_write()).
 */
int
drv_xe_ct_ring_write(
	uint32_t *ring,
	uint32_t ring_words,
	uint32_t head,
	uint32_t *tail,
	const uint32_t *message,
	uint32_t words)
{
	uint32_t free_words;
	uint32_t index;

	/* A head or tail outside the ring was not written by the driver or the GuC. */
	if (head >= ring_words)
		return EPROTO;
	if (*tail >= ring_words)
		return EPROTO;

	/* A message is a header and at most the format's longest body. */
	if (words == 0U || words > XE_CT_MESSAGE_WORDS)
		return EINVAL;

	/* The free words, one short of the receiver's head. */
	free_words = (head + ring_words - *tail - 1U) % ring_words;
	if (words > free_words)
		return ENOSPC;

	/* A message that would pass the end fills the rest with empty messages and starts over at 0. */
	if (*tail + words > ring_words) {
		for (index = *tail; index < ring_words; index++)
			ring[index] = 0U;

		*tail = 0U;
		return EAGAIN;
	}

	/* Copies the message and moves the tail past it. */
	for (index = 0U; index < words; index++)
		ring[*tail + index] = message[index];

	*tail = (*tail + words) % ring_words;

	/* Succeeded: the message is in the ring. */
	return 0;
}

/*
 * Reads one message at a ring's head.
 *
 * A message may wrap past the ring's end; its words are gathered in order.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (g2h_read()).
 */
int
drv_xe_ct_ring_read(
	const uint32_t *ring,
	uint32_t ring_words,
	uint32_t *head,
	uint32_t tail,
	uint32_t *message,
	uint32_t *words)
{
	uint32_t available;
	uint32_t length;
	uint32_t index;

	*words = 0U;

	/* A head or tail outside the ring was not written by the driver or the GuC. */
	if (*head >= ring_words)
		return EPROTO;
	if (tail >= ring_words)
		return EPROTO;

	/* An empty ring has nothing to read. */
	if (tail == *head)
		return 0;

	/* The message must lie within what the sender wrote. */
	available = (tail + ring_words - *head) % ring_words;
	length = (ring[*head] & XE_CT_WORDS_MASK) + 1U;
	if (length > available)
		return EPROTO;

	/* Gathers the message's words, past the ring's end if it wraps. */
	for (index = 0U; index < length; index++)
		message[index] = ring[(*head + index) % ring_words];

	*head = (*head + length) % ring_words;
	*words = length;

	/* Succeeded: one message read. */
	return 0;
}

/*
 * Takes apart a message read from the GuC-to-host ring.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ct.c
 * (parse_g2h_msg(), parse_g2h_response(), process_g2h_msg()).
 */
int
drv_xe_ct_parse(
	const uint32_t *message,
	uint32_t words,
	struct xe_ct_message *parsed)
{
	uint32_t register_message;

	/* A message holds at least its header and a register message's first word. */
	if (words < 2U)
		return EPROTO;
	if (((message[0] >> XE_CT_FORMAT_SHIFT) & XE_CT_FORMAT_MASK) != XE_CT_FORMAT_REGISTER)
		return EPROTO;

	/* Everything in this ring comes from the GuC. */
	register_message = message[1];
	if ((register_message & XE_HXG_FROM_GUC) == 0U)
		return EPROTO;

	/* The fields every message has; the words after the first are its payload. */
	parsed->fence = (message[0] >> XE_CT_FENCE_SHIFT) & XE_CT_FENCE_MASK;
	parsed->type = (register_message >> XE_HXG_TYPE_SHIFT) & XE_HXG_TYPE_MASK;
	parsed->data = 0U;
	parsed->error = 0U;
	parsed->hint = 0U;
	parsed->action = 0U;
	parsed->payload = message + 2U;
	parsed->payload_words = words - 2U;

	/* Sorts the message by its register message type. */
	switch (parsed->type) {
	case XE_HXG_TYPE_EVENT:
		/* An event names its action. */
		parsed->kind = XE_CT_EVENT;
		parsed->action = register_message & XE_HXG_ACTION_MASK;
		break;
	case XE_HXG_TYPE_SUCCESS:
	case XE_HXG_TYPE_RETRY:
	case XE_HXG_TYPE_BUSY:
		/* A success's data, or the reason of a retry or the count of a busy reply. */
		parsed->kind = XE_CT_REPLY;
		parsed->data = register_message & XE_HXG_DATA_MASK;
		break;
	case XE_HXG_TYPE_FAILURE:
		/* A failure's error and hint. */
		parsed->kind = XE_CT_REPLY;
		parsed->error = register_message & XE_HXG_ERROR_MASK;
		parsed->hint = (register_message >> XE_HXG_HINT_SHIFT) & XE_HXG_HINT_MASK;
		break;
	default:
		/* A request type, which the GuC never sends to the host. */
		return EPROTO;
	}

	/* Succeeded: the message is taken apart. */
	return 0;
}

/*
 * Classifies a status register value of a starting GuC.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc.c
 * (guc_load_done()).
 */
int
drv_xe_guc_status_done(
	uint32_t status)
{
	unsigned kernel;
	unsigned boot;
	size_t index;

	/* The kernel's state decides first: ready, or a failure it reported. */
	kernel = (status >> XE_GUC_STATUS_KERNEL_SHIFT) & XE_GUC_STATUS_KERNEL_MASK;
	if (kernel == XE_GUC_KERNEL_READY)
		return 1;

	for (index = 0U; index < sizeof(xe_guc_kernel_failures); index++) {
		if (kernel == xe_guc_kernel_failures[index])
			return -1;
	}

	/* Then the boot ROM's: a failure before the kernel ran. */
	boot = (status >> XE_GUC_STATUS_BOOT_SHIFT) & XE_GUC_STATUS_BOOT_MASK;
	for (index = 0U; index < sizeof(xe_guc_boot_failures); index++) {
		if (boot == xe_guc_boot_failures[index])
			return -1;
	}

	/* Anything else is a step on the way. */
	return 0;
}

/*
 * Writes what every ADS has: the zeroed blob, the scheduling policies, an
 * unmapped engine table, the doorbell count, and the GGTT addresses of the
 * policies, the system information and the private data.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (xe_guc_ads_populate_minimal(), guc_policies_init(),
 * guc_mapping_table_init_invalid(), guc_doorbell_init()).
 */
static void
xe_guc_abi_ads_common(
	uint8_t *blob,
	size_t bytes,
	uint32_t ads_address,
	uint32_t private_offset,
	uint32_t doorbells)
{
	size_t index;

	/* Starts from nothing: no register lists, no golden contexts, no capture lists. */
	for (index = 0U; index < bytes; index++)
		blob[index] = 0U;

	/* The scheduling policies, marked valid. */
	xe_guc_abi_write32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_PROMOTE_TIME, XE_ADS_PROMOTE_TIME_US);
	xe_guc_abi_write32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_WORK_ITEMS, XE_ADS_WORK_ITEMS);
	xe_guc_abi_write32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_FLAGS, 0U);
	xe_guc_abi_write32(blob, XE_ADS_POLICIES + XE_ADS_POLICY_VALID, 1U);

	/* No engine is mapped: every entry of the mapping table holds the instance count. */
	for (index = 0U; index < XE_ADS_CLASSES * XE_ADS_INSTANCES; index++)
		blob[XE_ADS_SYSTEM_INFO + XE_ADS_INFO_MAPPING + index] = (uint8_t)XE_ADS_UNMAPPED;

	/* The doorbells each SQIDI has. */
	xe_guc_abi_write32(blob, XE_ADS_SYSTEM_INFO + XE_ADS_INFO_DOORBELLS, doorbells);

	/* The GGTT addresses of the policies, the system information and the private data. */
	xe_guc_abi_write32(blob, XE_ADS_POLICIES_ADDRESS, ads_address + XE_ADS_POLICIES);
	xe_guc_abi_write32(blob, XE_ADS_SYSTEM_INFO_ADDRESS, ads_address + XE_ADS_SYSTEM_INFO);
	xe_guc_abi_write32(blob, XE_ADS_PRIVATE_DATA_ADDRESS, ads_address + private_offset);
}

/*
 * Lists the workarounds the GuC release knows on the workaround page, each
 * a key and word count and its data words, and gives the GuC the list's
 * address and size; an empty list is not given.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (guc_waklv_init(), guc_waklv_enable()).
 */
static int
xe_guc_abi_ads_workarounds(
	uint8_t *blob,
	uint32_t ads_address,
	const struct xe_ads_layout *layout,
	const struct xe_ads_config *config)
{
	const struct xe_guc_workaround *workaround;
	uint32_t used;
	unsigned index;
	unsigned word;

	/* Appends each workaround the release knows. */
	used = 0U;
	for (index = 0U; index < config->workaround_count; index++) {
		/* A workaround newer than the release is left out. */
		workaround = &config->workarounds[index];
		if (config->release < workaround->oldest_release)
			continue;

		/* The key-length word and the data must fit the page. */
		if (workaround->words > 2U)
			return EINVAL;
		if (used + (1U + workaround->words) * 4U > XE_ADS_WORKAROUND_BYTES)
			return E2BIG;

		/* The key and word count, then the data words. */
		xe_guc_abi_write32(blob,
				   layout->workarounds + used,
				   ((uint32_t)workaround->key << XE_KLV_KEY_SHIFT) | workaround->words);
		used += 4U;
		for (word = 0U; word < workaround->words; word++) {
			xe_guc_abi_write32(blob, layout->workarounds + used, workaround->data[word]);
			used += 4U;
		}
	}

	/* An empty list is not given to the GuC. */
	if (used == 0U)
		return 0;

	/* The list's GGTT address and size in bytes. */
	xe_guc_abi_write32(blob, XE_ADS_WORKAROUNDS_LOW, ads_address + layout->workarounds);
	xe_guc_abi_write32(blob, XE_ADS_WORKAROUNDS_HIGH, 0U);
	xe_guc_abi_write32(blob, XE_ADS_WORKAROUNDS_SIZE, used);

	/* Succeeded: the GuC finds the list. */
	return 0;
}

/*
 * Writes each engine's register list: the list's entries one after the
 * other after the fixed part, and in the engine's slot the list's address
 * and count.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (guc_mmio_reg_state_init(), guc_mmio_regset_write_one()).
 */
static int
xe_guc_abi_ads_registers(
	uint8_t *blob,
	uint32_t ads_address,
	const struct xe_ads_layout *layout,
	const struct xe_ads_config *config)
{
	const struct xe_ads_engine_registers *engine;
	uint32_t place;
	uint32_t slot;
	unsigned engine_index;
	unsigned entry;

	/* Lists follow each other from the start of their room. */
	place = layout->register_lists;
	for (engine_index = 0U; engine_index < config->engine_register_count; engine_index++) {
		engine = &config->engine_registers[engine_index];

		/* An engine without registers keeps its empty slot. */
		if (engine->count == 0U)
			continue;

		/* The engine must be one the ADS can name, and its list must fit the room. */
		if (engine->guc_class >= XE_ADS_CLASSES || engine->instance >= XE_ADS_INSTANCES)
			return E2BIG;
		if (engine->count > XE_ADS_REGISTERS_PER_ENGINE)
			return E2BIG;
		if ((uint64_t)place + (uint64_t)engine->count * XE_ADS_REGISTER_BYTES > layout->golden)
			return E2BIG;

		/* Each register's offset and flags; the GuC fills in the values. */
		for (entry = 0U; entry < engine->count; entry++) {
			xe_guc_abi_write32(blob, place + entry * XE_ADS_REGISTER_BYTES, engine->registers[entry].offset);
			xe_guc_abi_write32(blob, place + entry * XE_ADS_REGISTER_BYTES + 8U, engine->registers[entry].flags);
		}

		/* The engine's slot: the list's address and its count in the low half of the second word. */
		slot = XE_ADS_REGISTER_LISTS + (engine->guc_class * XE_ADS_INSTANCES + engine->instance) * XE_ADS_REGISTER_LIST_BYTES;
		xe_guc_abi_write32(blob, slot, ads_address + place);
		xe_guc_abi_write32(blob, slot + 4U, engine->count);

		place += engine->count * XE_ADS_REGISTER_BYTES;
	}

	/* Succeeded: every list is in place. */
	return 0;
}

/*
 * Writes each class's golden image address and engine state size; the
 * images themselves are copied in once they are recorded.  The GuC
 * restores only the engine state after a reset, so the size given is the
 * image's less what comes before its engine state.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_ads.c
 * (guc_golden_lrc_init()).
 */
static int
xe_guc_abi_ads_golden(
	uint8_t *blob,
	uint32_t ads_address,
	const struct xe_ads_layout *layout,
	const struct xe_ads_config *config)
{
	uint64_t used;
	uint32_t offset;
	unsigned guc_class;
	int error;

	/* Places each class's image and names it in the class's slots. */
	used = 0U;
	for (guc_class = 0U; guc_class < XE_ADS_CLASSES; guc_class++) {
		/* A class without engines or without an image is left zero. */
		error = drv_xe_ads_golden_offset(layout, config, guc_class, &offset);
		if (error != 0)
			continue;

		/* The image must hold more than what comes before its engine state. */
		if (config->golden_bytes[guc_class] <= config->engine_state_offset)
			return E2BIG;

		used = (uint64_t)offset - layout->golden + xe_guc_abi_page_align(config->golden_bytes[guc_class]);
		if (used > XE_ADS_GOLDEN_BYTES)
			return E2BIG;

		xe_guc_abi_write32(blob, XE_ADS_GOLDEN_CONTEXTS + guc_class * 4U, ads_address + offset);
		xe_guc_abi_write32(blob, XE_ADS_ENGINE_STATE_SIZES + guc_class * 4U, config->golden_bytes[guc_class] - config->engine_state_offset);
	}

	/* Succeeded: every image has its place. */
	return 0;
}

/* Rounds a size up to whole pages of the GuC's address space. */
static uint64_t
xe_guc_abi_page_align(
	uint64_t bytes)
{
	/* The next multiple of the page size. */
	return (bytes + XE_GUC_ABI_PAGE_BYTES - 1U) & ~((uint64_t)XE_GUC_ABI_PAGE_BYTES - 1U);
}

/* Reads a little-endian 32-bit word at a byte offset. */
static uint32_t
xe_guc_abi_read32(
	const uint8_t *bytes,
	size_t offset)
{
	uint32_t value;

	/* Assembles the word from its bytes, lowest first. */
	value = (uint32_t)bytes[offset];
	value |= (uint32_t)bytes[offset + 1U] << 8;
	value |= (uint32_t)bytes[offset + 2U] << 16;
	value |= (uint32_t)bytes[offset + 3U] << 24;

	/* The word. */
	return value;
}

/* Writes a little-endian 32-bit word at a byte offset. */
static void
xe_guc_abi_write32(
	uint8_t *bytes,
	size_t offset,
	uint32_t value)
{
	/* Stores the word's bytes, lowest first. */
	bytes[offset] = (uint8_t)value;
	bytes[offset + 1U] = (uint8_t)(value >> 8);
	bytes[offset + 2U] = (uint8_t)(value >> 16);
	bytes[offset + 3U] = (uint8_t)(value >> 24);
}

/* Splits a version word into its major (bits 23:16), minor (15:8) and patch (7:0). */
static void
xe_guc_abi_version(
	uint32_t word,
	unsigned *major,
	unsigned *minor,
	unsigned *patch)
{
	/* Each part is one byte. */
	*major = (word >> 16) & 0xffU;
	*minor = (word >> 8) & 0xffU;
	*patch = word & 0xffU;
}

/*
 * Builds the first word of a power management request.
 */
uint32_t
drv_xe_power_event(
	unsigned event,
	unsigned arguments)
{
	uint32_t word;

	/* The event above the count of its arguments. */
	word = ((uint32_t)(event & 0xffU) << XE_POWER_EVENT_SHIFT) | (uint32_t)(arguments & 0xffU);

	/* The word. */
	return word;
}

/*
 * Converts a raw frequency to MHz.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_guc_pc.c
 * (GT_FREQUENCY_MULTIPLIER, GT_FREQUENCY_SCALER, decode_freq()).
 */
uint32_t
drv_xe_frequency_decode(
	uint32_t raw)
{
	uint32_t mhz;

	/* Units of 50/3 MHz, rounded to the nearest MHz. */
	mhz = (raw * 50U + 1U) / 3U;

	/* The frequency in MHz. */
	return mhz;
}

/*
 * Reads a CSS header's sizes: the code is the module less the header, the
 * RSA key follows the code, and the bytes given must hold all three.
 * EINVAL for a header that is short or not the 128-byte header.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw.c
 * (parse_css_header()).
 */
static int
xe_guc_abi_css_sizes(
	const uint8_t *image,
	size_t bytes,
	uint32_t *code_bytes,
	uint32_t *rsa_bytes)
{
	uint32_t header_words;
	uint32_t module_words;
	uint32_t key_words;
	uint32_t modulus_words;
	uint32_t exponent_words;
	uint64_t needed;

	/* The header must be there to be read. */
	if (bytes < XE_CSS_HEADER_BYTES)
		return EINVAL;

	/* The header's size less the key's parts is the fixed header. */
	header_words = xe_guc_abi_read32(image, XE_CSS_HEADER_WORDS);
	key_words = xe_guc_abi_read32(image, XE_CSS_KEY_WORDS);
	modulus_words = xe_guc_abi_read32(image, XE_CSS_MODULUS_WORDS);
	exponent_words = xe_guc_abi_read32(image, XE_CSS_EXPONENT_WORDS);
	if ((uint64_t)key_words + modulus_words + exponent_words > header_words)
		return EINVAL;
	if ((uint64_t)(header_words - key_words - modulus_words - exponent_words) * 4U != XE_CSS_HEADER_BYTES)
		return EINVAL;

	/* The code is the module less its header; the key follows the code. */
	module_words = xe_guc_abi_read32(image, XE_CSS_MODULE_WORDS);
	if (module_words < header_words)
		return EINVAL;
	if ((uint64_t)(module_words - header_words) * 4U > UINT32_MAX || (uint64_t)key_words * 4U > UINT32_MAX)
		return EINVAL;
	*code_bytes = (module_words - header_words) * 4U;
	*rsa_bytes = key_words * 4U;

	/* The image must hold the header, the code and the key. */
	needed = (uint64_t)XE_CSS_HEADER_BYTES + *code_bytes + *rsa_bytes;
	if (needed > bytes)
		return EINVAL;

	/* Succeeded: the sizes describe the image. */
	return 0;
}

/*
 * Finds an entry of a CPD directory by its name and reports its offset
 * from the file's start.  EINVAL when the directory runs past the file,
 * names no such entry, or puts it at or past the end.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_uc_fw.c
 * (parse_cpd_header(), entry_offset()).
 */
static int
xe_guc_abi_cpd_entry(
	const uint8_t *image,
	size_t bytes,
	const char *name,
	uint32_t *offset)
{
	uint32_t count;
	uint32_t header_bytes;
	uint32_t index;
	uint32_t place;
	uint64_t end;
	const uint8_t *entry;
	unsigned letter;

	/* The header and every entry must lie in the file. */
	count = xe_guc_abi_read32(image, XE_CPD_ENTRY_COUNT);
	header_bytes = image[XE_CPD_HEADER_LENGTH];
	if (header_bytes < XE_CPD_HEADER_BYTES)
		return EINVAL;
	end = (uint64_t)header_bytes + (uint64_t)count * XE_CPD_ENTRY_BYTES;
	if (end > bytes)
		return EINVAL;

	/* The entry whose name is the one asked for, NUL-terminated within its twelve bytes or filling them. */
	for (index = 0U; index < count; index++) {
		entry = image + header_bytes + (size_t)index * XE_CPD_ENTRY_BYTES;
		for (letter = 0U; letter < XE_CPD_ENTRY_NAME_BYTES; letter++) {
			if ((uint8_t)name[letter] != entry[letter] || name[letter] == '\0')
				break;
		}
		if (letter == XE_CPD_ENTRY_NAME_BYTES || (name[letter] == '\0' && entry[letter] == 0U)) {
			place = xe_guc_abi_read32(entry, XE_CPD_ENTRY_OFFSET) & XE_CPD_ENTRY_OFFSET_MASK;
			if (place == 0U || place >= bytes)
				return EINVAL;
			*offset = place;
			return 0;
		}
	}

	/* No entry has the name. */
	return EINVAL;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Carries Vulkan Video H.264, H.265 and VP9 decode (VK_KHR_video_queue,
 * VK_KHR_video_decode_queue, VK_KHR_video_decode_h264,
 * VK_KHR_video_decode_h265 and VK_KHR_video_decode_vp9) to the native
 * renderer.
 *
 * The renderer is the authority on sessions, parameters and decoding; this
 * file checks what can be checked without it (the supported profiles, the
 * keys of the parameter sets), and encodes every call in the protocol's
 * ordinary form: a structure is its sType, its chain, then its fields in
 * declared order; a chain link is a 64-bit presence word followed by the next
 * known structure, and unknown structures are skipped; a pointer is a
 * presence word followed by what it points to; an array is a 64-bit count
 * followed by its elements.  The standard structures carry their one-bit
 * flags as one 32-bit word, packed by name with the first declared flag in
 * bit 0; a wider bit field (the H.265 HRD's per-sub-layer flags) is a word of
 * its own.  A narrow number is widened to 32 bits with its sign; an array of
 * bytes is a count and the bytes, an array of wider numbers a count and one
 * 32-bit word for each.  The H.264 sequence parameter set drops its VUI; the
 * H.265 structures are carried whole, VUI, HRD and sub-layers included, as
 * a renderer that rebuilds or reads the parameter sets may need any of them.
 * VP9 has no parameter sets; the arrays of its structures have fixed sizes
 * and are sent element by element without a count.
 */

#include <string.h>
#include "internal.h"

/* The largest enumeration the renderer answers in one reply: formats or session bindings. */
#define VIDEO_ENUMERATION_MAX 32U

/* How many sequence parameter set ids H.264 has (seq_parameter_set_id is 0 to 31). */
#define VIDEO_H264_SPS_IDS 32U

/* How many picture parameter set ids H.264 has (pic_parameter_set_id is 0 to 255). */
#define VIDEO_H264_PPS_IDS 256U

/* How many video parameter set ids H.265 has (vps_video_parameter_set_id is 0 to 15). */
#define VIDEO_H265_VPS_IDS 16U

/* How many sequence parameter set ids H.265 has (sps_seq_parameter_set_id is 0 to 15). */
#define VIDEO_H265_SPS_IDS 16U

/* How many picture parameter set ids H.265 has (pps_pic_parameter_set_id is 0 to 63). */
#define VIDEO_H265_PPS_IDS 64U

/* The words of the video parameter set keys: one bit for each H.265 VPS id. */
#define VIDEO_VPS_KEY_WORDS 1U

/*
 * The words of the sequence parameter set keys: one bit for each H.264 SPS
 * id, or for each H.265 (VPS id, SPS id) pair, the larger.
 */
#define VIDEO_SPS_KEY_WORDS (VIDEO_H265_VPS_IDS * VIDEO_H265_SPS_IDS / 32U)

/*
 * The words of the picture parameter set keys: one bit for each H.264 (SPS
 * id, PPS id) pair, or for each H.265 (VPS id, SPS id, PPS id) triple, the
 * larger.
 */
#define VIDEO_PPS_KEY_WORDS (VIDEO_H265_VPS_IDS * VIDEO_H265_SPS_IDS * VIDEO_H265_PPS_IDS / 32U)

/*
 * The keys of the parameter sets one parameters object holds, one bit for
 * each key the codec's sets can have.
 *
 * An object belongs to one session and so to one codec, which decides how a
 * set's ids make its key; H.264 has no video parameter sets and leaves
 * their words zero.
 */
struct vulkan_video_keys {
	uint32_t vps[VIDEO_VPS_KEY_WORDS];
	uint32_t sps[VIDEO_SPS_KEY_WORDS];
	uint32_t pps[VIDEO_PPS_KEY_WORDS];
};

/*
 * One video session parameters object as this library sees it: the keys of
 * the parameter sets it holds.
 *
 * The renderer keeps the parameter sets themselves.  The keys are kept here
 * so that adding a set whose key is already present is refused with the
 * standard error before the renderer is asked.  They change only after the
 * renderer accepted the change, under the application's external
 * synchronization of the object.
 */
struct vulkan_video_parameters {
	struct vulkan_object object;
	struct vulkan_video_keys keys;
};

static VkResult video_profile_check(struct VkPhysicalDevice_T *physical, const VkVideoProfileInfoKHR *profile);
static const VkBaseInStructure *video_find_input(const void *chain, VkStructureType type);
static VkBool32 video_known_input(VkStructureType type);
static void video_encode_struct(struct vulkan_writer *writer, const VkBaseInStructure *record);
static void video_encode_next(struct vulkan_writer *writer, const void *chain);
static void video_encode_fields(struct vulkan_writer *writer, const VkBaseInStructure *record);
static void video_encode_session_create(struct vulkan_writer *writer, const VkVideoSessionCreateInfoKHR *record);
static void video_encode_parameters_add(struct vulkan_writer *writer, const VkVideoDecodeH264SessionParametersAddInfoKHR *record);
static void video_encode_h265_parameters_add(struct vulkan_writer *writer, const VkVideoDecodeH265SessionParametersAddInfoKHR *record);
static void video_encode_begin(struct vulkan_writer *writer, const VkVideoBeginCodingInfoKHR *record);
static void video_encode_slot(struct vulkan_writer *writer, const VkVideoReferenceSlotInfoKHR *record);
static void video_encode_resource(struct vulkan_writer *writer, const VkVideoPictureResourceInfoKHR *record);
static void video_encode_decode(struct vulkan_writer *writer, const VkVideoDecodeInfoKHR *record);
static void video_encode_picture(struct vulkan_writer *writer, const VkVideoDecodeH264PictureInfoKHR *record);
static void video_encode_sps(struct vulkan_writer *writer, const StdVideoH264SequenceParameterSet *record);
static void video_encode_pps(struct vulkan_writer *writer, const StdVideoH264PictureParameterSet *record);
static void video_encode_scaling(struct vulkan_writer *writer, const StdVideoH264ScalingLists *record);
static void video_encode_std_picture(struct vulkan_writer *writer, const StdVideoDecodeH264PictureInfo *record);
static void video_encode_std_reference(struct vulkan_writer *writer, const StdVideoDecodeH264ReferenceInfo *record);
static uint32_t video_sps_flags(const StdVideoH264SpsFlags *flags);
static uint32_t video_pps_flags(const StdVideoH264PpsFlags *flags);
static uint32_t video_picture_flags(const StdVideoDecodeH264PictureInfoFlags *flags);
static uint32_t video_reference_flags(const StdVideoDecodeH264ReferenceInfoFlags *flags);
static void video_encode_h265_picture(struct vulkan_writer *writer, const VkVideoDecodeH265PictureInfoKHR *record);
static void video_encode_h265_vps(struct vulkan_writer *writer, const StdVideoH265VideoParameterSet *record);
static void video_encode_h265_sps(struct vulkan_writer *writer, const StdVideoH265SequenceParameterSet *record);
static void video_encode_h265_pps(struct vulkan_writer *writer, const StdVideoH265PictureParameterSet *record);
static void video_encode_h265_ptl(struct vulkan_writer *writer, const StdVideoH265ProfileTierLevel *record);
static void video_encode_h265_dpb(struct vulkan_writer *writer, const StdVideoH265DecPicBufMgr *record);
static void video_encode_h265_hrd(struct vulkan_writer *writer, const StdVideoH265HrdParameters *record, uint32_t sub_layers);
static void video_encode_h265_sub_layers(struct vulkan_writer *writer, const StdVideoH265SubLayerHrdParameters *records, uint32_t sub_layers);
static void video_encode_h265_scaling(struct vulkan_writer *writer, const StdVideoH265ScalingLists *record);
static void video_encode_h265_vui(struct vulkan_writer *writer, const StdVideoH265SequenceParameterSetVui *record, uint32_t sub_layers);
static void video_encode_h265_palette(struct vulkan_writer *writer, const StdVideoH265PredictorPaletteEntries *record);
static void video_encode_h265_short_term(struct vulkan_writer *writer, const StdVideoH265ShortTermRefPicSet *record);
static void video_encode_h265_long_term(struct vulkan_writer *writer, const StdVideoH265LongTermRefPicsSps *record);
static void video_encode_h265_std_picture(struct vulkan_writer *writer, const StdVideoDecodeH265PictureInfo *record);
static void video_encode_h265_std_reference(struct vulkan_writer *writer, const StdVideoDecodeH265ReferenceInfo *record);
static void video_write_wide_array(struct vulkan_writer *writer, const uint16_t *elements, uint32_t count);
static void video_write_word_array(struct vulkan_writer *writer, const uint32_t *elements, uint32_t count);
static uint32_t video_h265_vps_flags(const StdVideoH265VpsFlags *flags);
static uint32_t video_h265_ptl_flags(const StdVideoH265ProfileTierLevelFlags *flags);
static uint32_t video_h265_hrd_flags(const StdVideoH265HrdFlags *flags);
static uint32_t video_h265_vui_flags(const StdVideoH265SpsVuiFlags *flags);
static uint32_t video_h265_sps_flags(const StdVideoH265SpsFlags *flags);
static uint32_t video_h265_short_term_flags(const StdVideoH265ShortTermRefPicSetFlags *flags);
static uint32_t video_h265_pps_flags(const StdVideoH265PpsFlags *flags);
static uint32_t video_h265_picture_flags(const StdVideoDecodeH265PictureInfoFlags *flags);
static uint32_t video_h265_reference_flags(const StdVideoDecodeH265ReferenceInfoFlags *flags);
static void video_encode_vp9_picture(struct vulkan_writer *writer, const VkVideoDecodeVP9PictureInfoKHR *record);
static void video_encode_vp9_std_picture(struct vulkan_writer *writer, const StdVideoDecodeVP9PictureInfo *record);
static void video_encode_vp9_color(struct vulkan_writer *writer, const StdVideoVP9ColorConfig *record);
static void video_encode_vp9_filter(struct vulkan_writer *writer, const StdVideoVP9LoopFilter *record);
static void video_encode_vp9_segmentation(struct vulkan_writer *writer, const StdVideoVP9Segmentation *record);
static uint32_t video_vp9_picture_flags(const StdVideoDecodeVP9PictureInfoFlags *flags);
static uint32_t video_vp9_color_flags(const StdVideoVP9ColorConfigFlags *flags);
static uint32_t video_vp9_filter_flags(const StdVideoVP9LoopFilterFlags *flags);
static uint32_t video_vp9_segmentation_flags(const StdVideoVP9SegmentationFlags *flags);
static void video_encode_output_request(struct vulkan_writer *writer, VkBaseOutStructure *record);
static void video_decode_output(struct vulkan_reader *reader, VkBaseOutStructure *record);
static void video_decode_next(struct vulkan_reader *reader, VkBaseOutStructure *chain);
static void video_decode_fields(struct vulkan_reader *reader, VkBaseOutStructure *record);
static VkResult video_enumeration_reply(struct vulkan_context *context, struct vulkan_reader *reader, uint32_t *count);
static struct vulkan_video_parameters *video_parameters_object(VkVideoSessionParametersKHR parameters);
static VkResult video_keys_add(struct vulkan_video_keys *keys, const VkVideoDecodeH264SessionParametersAddInfoKHR *add, VkBool32 replace);
static VkResult video_h265_keys_add(struct vulkan_video_keys *keys, const VkVideoDecodeH265SessionParametersAddInfoKHR *add, VkBool32 replace);
static VkResult video_key_take(uint32_t *words, uint32_t index, VkBool32 replace);
static VkBool32 video_key_test(const uint32_t *words, uint32_t index);
static void video_key_set(uint32_t *words, uint32_t index);
static VkResult video_keys_add_h264(struct vulkan_video_keys *keys, uint32_t sps_count, const StdVideoH264SequenceParameterSet *spss, uint32_t pps_count, const StdVideoH264PictureParameterSet *ppss, VkBool32 replace);
static void video_encode_encode(struct vulkan_writer *writer, const VkVideoEncodeInfoKHR *record);
static void video_encode_h264_encode_parameters_add(struct vulkan_writer *writer, const VkVideoEncodeH264SessionParametersAddInfoKHR *record);
static void video_encode_h264_encode_picture(struct vulkan_writer *writer, const VkVideoEncodeH264PictureInfoKHR *record);
static void video_encode_h264_encode_slice(struct vulkan_writer *writer, const VkVideoEncodeH264NaluSliceInfoKHR *record);
static void video_encode_h264_encode_std_picture(struct vulkan_writer *writer, const StdVideoEncodeH264PictureInfo *record);
static void video_encode_h264_encode_std_reference(struct vulkan_writer *writer, const StdVideoEncodeH264ReferenceInfo *record);
static void video_encode_h264_encode_std_slice(struct vulkan_writer *writer, const StdVideoEncodeH264SliceHeader *record);
static void video_encode_h264_encode_ref_lists(struct vulkan_writer *writer, const StdVideoEncodeH264ReferenceListsInfo *record);
static void video_encode_h264_encode_weight_table(struct vulkan_writer *writer, const StdVideoEncodeH264WeightTable *record);
static void video_encode_rate_control(struct vulkan_writer *writer, const VkVideoEncodeRateControlInfoKHR *record);
static uint32_t video_h264_encode_picture_flags(const StdVideoEncodeH264PictureInfoFlags *flags);
static uint32_t video_h264_encode_reference_flags(const StdVideoEncodeH264ReferenceInfoFlags *flags);
static uint32_t video_h264_encode_slice_flags(const StdVideoEncodeH264SliceHeaderFlags *flags);
static uint32_t video_h264_encode_ref_lists_flags(const StdVideoEncodeH264ReferenceListsInfoFlags *flags);
static void video_destroy(VkDevice device, uint64_t handle, uint32_t opcode, const VkAllocationCallbacks *allocator);

/*
 * Checks that every profile of an image or format query is a supported H.264, H.265 or VP9 decode profile.
 */
VkResult
vulkan_video_profile_list_check(
	struct VkPhysicalDevice_T *physical,
	const VkVideoProfileListInfoKHR *list)
{
	uint32_t index;
	VkResult status;

	/* An empty list names no profile the picture could be decoded with. */
	if (list->profileCount == 0)
		return VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;

	/* Refuses the list at its first unsupported profile, with that profile's reason. */
	for (index = 0; index < list->profileCount; index++) {
		status = video_profile_check(physical, &list->pProfiles[index]);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Succeeded: every listed profile is a supported decode profile. */
	return VK_SUCCESS;
}

/*
 * Reports the decode limits of one video profile.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceVideoCapabilitiesKHR(
	VkPhysicalDevice physicalDevice,
	const VkVideoProfileInfoKHR *pVideoProfile,
	VkVideoCapabilitiesKHR *pCapabilities)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;
	VkBool32 present;

	/* Refuses a profile this library does not implement with the standard reason. */
	physical = vulkan_physical_device(physicalDevice);
	status = video_profile_check(physical, pVideoProfile);
	if (status != VK_SUCCESS)
		return status;

	/*
	 * Sends the profile and the shape of the caller's output chain, so the
	 * renderer answers exactly the capability records the caller chained.
	 */
	vulkan_writer_init_for_object(&writer, &physical->object);
	vulkan_command_begin(&writer, GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_CAPABILITIES);
	vulkan_write_u64(&writer, physical->object.wire_id);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pVideoProfile);
	vulkan_write_u64(&writer, 1);
	video_encode_output_request(&writer, (VkBaseOutStructure *)pCapabilities);
	status = vulkan_command_execute(physical->object.context, &writer, 4096, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(physical->object.context, &reader, status);
		return status;
	}

	/* Fills the caller's records in place, keeping every header and chain link. */
	/* Reads the optional filled output chain if present. */
	present = vulkan_reply_pointer(&reader);
	if (present)
		video_decode_output(&reader, (VkBaseOutStructure *)pCapabilities);

	/* A malformed answer is terminal for the session, as for every reply. */
	status = vulkan_reply_finish(physical->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the caller holds the profile's limits. */
	return VK_SUCCESS;
}

/*
 * Enumerates the image formats a video profile decodes into.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceVideoFormatPropertiesKHR(
	VkPhysicalDevice physicalDevice,
	const VkPhysicalDeviceVideoFormatInfoKHR *pVideoFormatInfo,
	uint32_t *pVideoFormatPropertyCount,
	VkVideoFormatPropertiesKHR *pVideoFormatProperties)
{
	struct VkPhysicalDevice_T *physical;
	const VkVideoProfileListInfoKHR *list;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkVideoFormatPropertiesKHR formats[VIDEO_ENUMERATION_MAX];
	VkImageUsageFlags video_usage;
	VkResult status;
	uint32_t count;
	uint32_t index;

	/* The query names its profiles in a profile list, which must name supported decode profiles. */
	physical = vulkan_physical_device(physicalDevice);
	list = (const VkVideoProfileListInfoKHR *)video_find_input(pVideoFormatInfo->pNext, VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR);
	if (list == NULL)
		return VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;

	/* Refuses the first unsupported profile with its standard reason. */
	status = vulkan_video_profile_list_check(physical, list);
	if (status != VK_SUCCESS)
		return status;

	/*
	 * Decode pictures may also be copied into a staging buffer for host
	 * readback, and sampled through views of their planes; the renderer
	 * answers which of these its decoder's pictures take.
	 */
	video_usage = VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	if ((pVideoFormatInfo->imageUsage & ~video_usage) != 0)
		return VK_ERROR_IMAGE_USAGE_NOT_SUPPORTED_KHR;

	/* Asks for every format at once; the renderer has far fewer than the reply holds. */
	vulkan_writer_init_for_object(&writer, &physical->object);
	vulkan_command_begin(&writer, GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_FORMAT_PROPERTIES);
	vulkan_write_u64(&writer, physical->object.wire_id);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pVideoFormatInfo);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u32(&writer, VIDEO_ENUMERATION_MAX);
	vulkan_write_u64(&writer, VIDEO_ENUMERATION_MAX);
	status = vulkan_command_execute(physical->object.context, &writer, 4096, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(physical->object.context, &reader, status);
		return status;
	}

	/* Reads the format count, which cannot exceed what was asked for. */
	status = video_enumeration_reply(physical->object.context, &reader, &count);
	if (status != VK_SUCCESS)
		return status;

	/* Decodes every format into private storage before touching the caller's array. */
	memset(formats, 0, sizeof(formats));
	for (index = 0; index < count; index++) {
		formats[index].sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
		video_decode_output(&reader, (VkBaseOutStructure *)&formats[index]);
	}

	/* A malformed answer is terminal for the session, as for every reply. */
	status = vulkan_reply_finish(physical->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS)
		return status;

	/* A null array is the standard count query. */
	if (pVideoFormatProperties == NULL) {
		*pVideoFormatPropertyCount = count;
		return VK_SUCCESS;
	}

	/* Copies the fields of the formats that fit, keeping each caller header and chain. */
	for (index = 0; index < count && index < *pVideoFormatPropertyCount; index++) {
		pVideoFormatProperties[index].format = formats[index].format;
		pVideoFormatProperties[index].componentMapping = formats[index].componentMapping;
		pVideoFormatProperties[index].imageCreateFlags = formats[index].imageCreateFlags;
		pVideoFormatProperties[index].imageType = formats[index].imageType;
		pVideoFormatProperties[index].imageTiling = formats[index].imageTiling;
		pVideoFormatProperties[index].imageUsageFlags = formats[index].imageUsageFlags;
	}

	/* A caller array smaller than the format count receives a prefix and VK_INCOMPLETE. */
	*pVideoFormatPropertyCount = index;
	if (index < count)
		return VK_INCOMPLETE;

	/* Succeeded: the caller holds every format the profiles decode into. */
	return VK_SUCCESS;
}

/*
 * Creates a video session on the native renderer.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateVideoSessionKHR(
	VkDevice device,
	const VkVideoSessionCreateInfoKHR *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkVideoSessionKHR *pVideoSession)
{
	struct VkDevice_T *owner;
	struct vulkan_object *object;
	struct vulkan_writer writer;
	VkResult status;
	uint64_t handle;

	/* Reserves the local session and its never-reused identity before the renderer acts. */
	owner = vulkan_device(device);
	status = vulkan_object_alloc(sizeof(*object), __alignof__(struct vulkan_object), VULKAN_OBJECT_VIDEO_SESSION, &owner->object, owner->object.context, pAllocator, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, &object);
	if (status != VK_SUCCESS)
		return status;

	/* A failed identity reservation leaves no inaccessible local allocation. */
	status = vulkan_object_reserve_id(object);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* The renderer checks the queue family, profile, limits and header version. */
	vulkan_writer_init_for_object(&writer, object);
	vulkan_command_begin(&writer, GPU_OP_CREATE_VIDEO_SESSION);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pCreateInfo);
	status = vulkan_object_create_complete(owner, object, &writer, GPU_OP_DESTROY_VIDEO_SESSION);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* Changes the caller's output only after both sides created the session. */
	handle = vulkan_nondispatchable_handle(object);
	*pVideoSession = (VkVideoSessionKHR)(uintptr_t)handle;

	/* Succeeded: the handle owns one renderer video session. */
	return VK_SUCCESS;
}

/*
 * Destroys a video session; memory bound to it stays the caller's.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroyVideoSessionKHR(
	VkDevice device,
	VkVideoSessionKHR videoSession,
	const VkAllocationCallbacks *pAllocator)
{
	/* Withdraws the renderer session, then the local record. */
	video_destroy(device, (uint64_t)(uintptr_t)videoSession, GPU_OP_DESTROY_VIDEO_SESSION, pAllocator);

	/* Succeeded: a null handle is ignored and the session is gone. */
	return;
}

/*
 * Enumerates the memory a video session needs bound before it decodes.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetVideoSessionMemoryRequirementsKHR(
	VkDevice device,
	VkVideoSessionKHR videoSession,
	uint32_t *pMemoryRequirementsCount,
	VkVideoSessionMemoryRequirementsKHR *pMemoryRequirements)
{
	struct VkDevice_T *owner;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkVideoSessionMemoryRequirementsKHR bindings[VIDEO_ENUMERATION_MAX];
	VkResult status;
	uint32_t count;
	uint32_t index;

	/* Asks for every binding at once; a session has at most the DPB slots and four stores. */
	owner = vulkan_device(device);
	vulkan_writer_init_for_object(&writer, &owner->object);
	vulkan_command_begin(&writer, GPU_OP_GET_VIDEO_SESSION_MEMORY_REQUIREMENTS);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_encode_handle(&writer, (uint64_t)(uintptr_t)videoSession);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u32(&writer, VIDEO_ENUMERATION_MAX);
	vulkan_write_u64(&writer, VIDEO_ENUMERATION_MAX);
	status = vulkan_command_execute(owner->object.context, &writer, 4096, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(owner->object.context, &reader, status);
		return status;
	}

	/* Reads the binding count, which cannot exceed what was asked for. */
	status = video_enumeration_reply(owner->object.context, &reader, &count);
	if (status != VK_SUCCESS)
		return status;

	/* Decodes every binding into private storage before touching the caller's array. */
	memset(bindings, 0, sizeof(bindings));
	for (index = 0; index < count; index++) {
		bindings[index].sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR;
		video_decode_output(&reader, (VkBaseOutStructure *)&bindings[index]);
	}

	/* A malformed answer is terminal for the session, as for every reply. */
	status = vulkan_reply_finish(owner->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS)
		return status;

	/* A null array is the standard count query. */
	if (pMemoryRequirements == NULL) {
		*pMemoryRequirementsCount = count;
		return VK_SUCCESS;
	}

	/* Copies the bindings that fit, keeping each caller header and chain. */
	for (index = 0; index < count && index < *pMemoryRequirementsCount; index++) {
		pMemoryRequirements[index].memoryBindIndex = bindings[index].memoryBindIndex;
		pMemoryRequirements[index].memoryRequirements = bindings[index].memoryRequirements;
	}

	/* A caller array smaller than the binding count receives a prefix and VK_INCOMPLETE. */
	*pMemoryRequirementsCount = index;
	if (index < count)
		return VK_INCOMPLETE;

	/* Succeeded: the caller holds every binding the session needs. */
	return VK_SUCCESS;
}

/*
 * Binds device memory to the bindings of a video session.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkBindVideoSessionMemoryKHR(
	VkDevice device,
	VkVideoSessionKHR videoSession,
	uint32_t bindSessionMemoryInfoCount,
	const VkBindVideoSessionMemoryInfoKHR *pBindSessionMemoryInfos)
{
	struct VkDevice_T *owner;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;
	uint32_t index;

	/* Sends every binding; the renderer checks the indices, sizes and memory types. */
	owner = vulkan_device(device);
	vulkan_writer_init_for_object(&writer, &owner->object);
	vulkan_command_begin(&writer, GPU_OP_BIND_VIDEO_SESSION_MEMORY);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_encode_handle(&writer, (uint64_t)(uintptr_t)videoSession);
	vulkan_write_u32(&writer, bindSessionMemoryInfoCount);
	vulkan_write_u64(&writer, bindSessionMemoryInfoCount);
	for (index = 0; index < bindSessionMemoryInfoCount; index++)
		video_encode_struct(&writer, (const VkBaseInStructure *)&pBindSessionMemoryInfos[index]);

	/* The renderer's result is the call's result. */
	status = vulkan_command_execute(owner->object.context, &writer, 16, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	status = vulkan_reply_finish(owner->object.context, &reader, status);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the bindings hold the given memory. */
	return VK_SUCCESS;
}

/*
 * Creates a video session parameters object holding H.264 or H.265 parameter sets.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateVideoSessionParametersKHR(
	VkDevice device,
	const VkVideoSessionParametersCreateInfoKHR *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkVideoSessionParametersKHR *pVideoSessionParameters)
{
	struct VkDevice_T *owner;
	struct vulkan_object *object;
	struct vulkan_video_parameters *parameters;
	struct vulkan_video_parameters *source;
	const VkVideoDecodeH264SessionParametersCreateInfoKHR *h264;
	const VkVideoEncodeH264SessionParametersCreateInfoKHR *h264_enc;
	const VkVideoDecodeH265SessionParametersCreateInfoKHR *h265;
	struct vulkan_writer writer;
	VkResult status;
	uint64_t handle;

	/* Reserves the local object before the renderer acts. */
	owner = vulkan_device(device);
	status = vulkan_object_alloc(sizeof(*parameters), __alignof__(struct vulkan_video_parameters), VULKAN_OBJECT_VIDEO_SESSION_PARAMETERS, &owner->object, owner->object.context, pAllocator, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT, &object);
	if (status != VK_SUCCESS)
		return status;

	/* A new object starts with the keys of its template, which its own sets may replace. */
	parameters = (struct vulkan_video_parameters *)object;
	source = video_parameters_object(pCreateInfo->videoSessionParametersTemplate);
	if (source != NULL)
		parameters->keys = source->keys;

	/* Takes the keys of the H.264 sets the create call adds, refusing an id outside H.264. */
	h264 = (const VkVideoDecodeH264SessionParametersCreateInfoKHR *)video_find_input(pCreateInfo->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR);
	if (h264 != NULL && h264->pParametersAddInfo != NULL) {
		status = video_keys_add(&parameters->keys, h264->pParametersAddInfo, VK_TRUE);
		if (status != VK_SUCCESS) {
			vulkan_object_free(object);
			return status;
		}
	}

	/* Takes the keys of the H.264 encode sets the create call adds, refusing an id outside H.264. */
	h264_enc = (const VkVideoEncodeH264SessionParametersCreateInfoKHR *)video_find_input(pCreateInfo->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR);
	if (h264_enc != NULL && h264_enc->pParametersAddInfo != NULL) {
		status = video_keys_add_h264(&parameters->keys,
					     h264_enc->pParametersAddInfo->stdSPSCount,
					     h264_enc->pParametersAddInfo->pStdSPSs,
					     h264_enc->pParametersAddInfo->stdPPSCount,
					     h264_enc->pParametersAddInfo->pStdPPSs,
					     VK_TRUE);
		if (status != VK_SUCCESS) {
			vulkan_object_free(object);
			return status;
		}
	}

	/* Takes the keys of the H.265 sets the create call adds, refusing an id outside H.265. */
	h265 = (const VkVideoDecodeH265SessionParametersCreateInfoKHR *)video_find_input(pCreateInfo->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR);
	if (h265 != NULL && h265->pParametersAddInfo != NULL) {
		status = video_h265_keys_add(&parameters->keys, h265->pParametersAddInfo, VK_TRUE);
		if (status != VK_SUCCESS) {
			vulkan_object_free(object);
			return status;
		}
	}

	/* A failed identity reservation leaves no inaccessible local allocation. */
	status = vulkan_object_reserve_id(object);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* The renderer copies the template and keeps the parameter sets. */
	vulkan_writer_init_for_object(&writer, object);
	vulkan_command_begin(&writer, GPU_OP_CREATE_VIDEO_SESSION_PARAMETERS);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pCreateInfo);
	status = vulkan_object_create_complete(owner, object, &writer, GPU_OP_DESTROY_VIDEO_SESSION_PARAMETERS);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		vulkan_object_free(object);
		return status;
	}

	/* Changes the caller's output only after both sides created the object. */
	handle = vulkan_nondispatchable_handle(object);
	*pVideoSessionParameters = (VkVideoSessionParametersKHR)(uintptr_t)handle;

	/* Succeeded: the handle owns one renderer parameters object. */
	return VK_SUCCESS;
}

/*
 * Adds H.264 or H.265 parameter sets to a video session parameters object.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkUpdateVideoSessionParametersKHR(
	VkDevice device,
	VkVideoSessionParametersKHR videoSessionParameters,
	const VkVideoSessionParametersUpdateInfoKHR *pUpdateInfo)
{
	struct VkDevice_T *owner;
	struct vulkan_video_parameters *parameters;
	const VkVideoDecodeH264SessionParametersAddInfoKHR *add;
	const VkVideoEncodeH264SessionParametersAddInfoKHR *enc_add;
	const VkVideoDecodeH265SessionParametersAddInfoKHR *h265_add;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	struct vulkan_video_keys keys;
	VkResult status;

	/*
	 * Works on a copy of the keys: an update that adds a key already present
	 * is refused whole, and the keys change only once the renderer agrees.
	 */
	owner = vulkan_device(device);
	parameters = video_parameters_object(videoSessionParameters);
	keys = parameters->keys;
	add = (const VkVideoDecodeH264SessionParametersAddInfoKHR *)video_find_input(pUpdateInfo->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR);
	if (add != NULL) {
		status = video_keys_add(&keys, add, VK_FALSE);
		if (status != VK_SUCCESS)
			return status;
	}

	/* The same for H.264 encode sets. */
	enc_add = (const VkVideoEncodeH264SessionParametersAddInfoKHR *)video_find_input(pUpdateInfo->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR);
	if (enc_add != NULL) {
		status = video_keys_add_h264(&keys, enc_add->stdSPSCount, enc_add->pStdSPSs, enc_add->stdPPSCount, enc_add->pStdPPSs, VK_FALSE);
		if (status != VK_SUCCESS)
			return status;
	}

	/* The same for H.265 sets, whose keys also name their video parameter set. */
	h265_add = (const VkVideoDecodeH265SessionParametersAddInfoKHR *)video_find_input(pUpdateInfo->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR);
	if (h265_add != NULL) {
		status = video_h265_keys_add(&keys, h265_add, VK_FALSE);
		if (status != VK_SUCCESS)
			return status;
	}

	/* The renderer checks the update sequence count and keeps the new sets. */
	vulkan_writer_init_for_object(&writer, &parameters->object);
	vulkan_command_begin(&writer, GPU_OP_UPDATE_VIDEO_SESSION_PARAMETERS);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u64(&writer, parameters->object.wire_id);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pUpdateInfo);
	status = vulkan_command_execute(owner->object.context, &writer, 16, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	status = vulkan_reply_finish(owner->object.context, &reader, status);
	if (status != VK_SUCCESS)
		return status;

	/* Publishes the keys the renderer now holds. */
	parameters->keys = keys;

	/* Succeeded: the object holds the added parameter sets. */
	return VK_SUCCESS;
}

/*
 * Destroys a video session parameters object.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroyVideoSessionParametersKHR(
	VkDevice device,
	VkVideoSessionParametersKHR videoSessionParameters,
	const VkAllocationCallbacks *pAllocator)
{
	/* Withdraws the renderer object, then the local record. */
	video_destroy(device, (uint64_t)(uintptr_t)videoSessionParameters, GPU_OP_DESTROY_VIDEO_SESSION_PARAMETERS, pAllocator);

	/* Succeeded: a null handle is ignored and the object is gone. */
	return;
}

/*
 * Records the start of a video coding scope and the pictures it binds.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdBeginVideoCodingKHR(
	VkCommandBuffer commandBuffer,
	const VkVideoBeginCodingInfoKHR *pBeginInfo)
{
	struct vulkan_writer writer;
	VkBool32 active;

	/* Keeps the first recording failure for vkEndCommandBuffer to report. */
	active = vulkan_command_record_begin(commandBuffer, &writer, GPU_OP_CMD_BEGIN_VIDEO_CODING);
	if (!active)
		return;

	/* Copies the scope's session, parameters and bound pictures into the record. */
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pBeginInfo);
	vulkan_command_record_finish(commandBuffer, &writer);

	/* Succeeded: the command is recorded or its failure is kept by the command buffer. */
	return;
}


/*
 * Records the end of a video coding scope.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdEndVideoCodingKHR(
	VkCommandBuffer commandBuffer,
	const VkVideoEndCodingInfoKHR *pEndCodingInfo)
{
	struct vulkan_writer writer;
	VkBool32 active;

	/* Keeps the first recording failure for vkEndCommandBuffer to report. */
	active = vulkan_command_record_begin(commandBuffer, &writer, GPU_OP_CMD_END_VIDEO_CODING);
	if (!active)
		return;

	/* Copies the end record. */
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pEndCodingInfo);
	vulkan_command_record_finish(commandBuffer, &writer);

	/* Succeeded: the command is recorded or its failure is kept by the command buffer. */
	return;
}


/*
 * Records a video coding control operation, such as resetting the session.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdControlVideoCodingKHR(
	VkCommandBuffer commandBuffer,
	const VkVideoCodingControlInfoKHR *pCodingControlInfo)
{
	struct vulkan_writer writer;
	VkBool32 active;

	/* Keeps the first recording failure for vkEndCommandBuffer to report. */
	active = vulkan_command_record_begin(commandBuffer, &writer, GPU_OP_CMD_CONTROL_VIDEO_CODING);
	if (!active)
		return;

	/* Copies the control flags. */
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pCodingControlInfo);
	vulkan_command_record_finish(commandBuffer, &writer);

	/* Succeeded: the command is recorded or its failure is kept by the command buffer. */
	return;
}


/*
 * Records the decode of one H.264 picture.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdDecodeVideoKHR(
	VkCommandBuffer commandBuffer,
	const VkVideoDecodeInfoKHR *pDecodeInfo)
{
	struct vulkan_writer writer;
	VkBool32 active;

	/* Keeps the first recording failure for vkEndCommandBuffer to report. */
	active = vulkan_command_record_begin(commandBuffer, &writer, GPU_OP_CMD_DECODE_VIDEO);
	if (!active)
		return;

	/*
	 * Copies the bitstream range, the pictures and the H.264 picture and
	 * reference information, so the caller's storage is free once this returns.
	 */
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pDecodeInfo);
	vulkan_command_record_finish(commandBuffer, &writer);

	/* Succeeded: the command is recorded or its failure is kept by the command buffer. */
	return;
}

/*
 * Queries the video encode quality level properties for one video profile.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(
	VkPhysicalDevice physicalDevice,
	const VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR *pQualityLevelInfo,
	VkVideoEncodeQualityLevelPropertiesKHR *pQualityLevelProperties)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;
	VkResult result;
	VkBool32 present;

	/* Only a device whose native word promised video encode answers this query. */
	physical = vulkan_physical_device(physicalDevice);
	if ((physical->supported_extensions & VULKAN_DEVICE_VIDEO_ENCODE_QUEUE) == 0)
		return VK_ERROR_FEATURE_NOT_PRESENT;

	/* Refuses profiles this device does not encode before asking the renderer. */
	status = video_profile_check(physical, pQualityLevelInfo->pVideoProfile);
	if (status != VK_SUCCESS)
		return status;

	/* Sends the quality level query and the shape of the output chain to fill. */
	vulkan_writer_init_for_object(&writer, &physical->object);
	vulkan_command_begin(&writer, GPU_OP_GET_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES);
	vulkan_write_u64(&writer, physical->object.wire_id);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pQualityLevelInfo);
	vulkan_write_u64(&writer, 1);
	video_encode_output_request(&writer, (VkBaseOutStructure *)pQualityLevelProperties);
	status = vulkan_command_execute(physical->object.context, &writer, 128, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(physical->object.context, &reader, status);
		return status;
	}

	/* Reads the Vulkan result and, on success, fills the caller's output chain. */
	result = (VkResult)(int32_t)vulkan_read_u32(&reader);
	if (result != VK_SUCCESS) {
		status = vulkan_reply_finish(physical->object.context, &reader, VK_SUCCESS);
		if (status != VK_SUCCESS)
			return status;
		return result;
	}

	/* Reads the optional filled output chain if present. */
	present = vulkan_reply_pointer(&reader);
	if (present)
		video_decode_output(&reader, (VkBaseOutStructure *)pQualityLevelProperties);
	else
		reader.error = VK_ERROR_DEVICE_LOST;
	status = vulkan_reply_finish(physical->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the quality level properties are filled. */
	return VK_SUCCESS;
}

/*
 * Reads the encoded parameter sets (such as Annex-B SPS and PPS) of a parameters object.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetEncodedVideoSessionParametersKHR(
	VkDevice device,
	const VkVideoEncodeSessionParametersGetInfoKHR *pVideoSessionParametersInfo,
	VkVideoEncodeSessionParametersFeedbackInfoKHR *pFeedbackInfo,
	size_t *pDataSize,
	void *pData)
{
	struct VkDevice_T *owner;
	struct vulkan_video_parameters *parameters;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;
	VkResult result;
	VkBool32 present;
	uint64_t written;
	size_t copy_size;
	size_t reply_max;

	uint64_t capacity;
	uint32_t has_data;

	/* Resolves the owning device and parameters object. */
	owner = vulkan_device(device);
	parameters = video_parameters_object(pVideoSessionParametersInfo->videoSessionParameters);
	reply_max = 128;
	capacity = 0;
	has_data = 0;
	if (pData != NULL) {
		capacity = (uint64_t)*pDataSize;
		has_data = 1U;
		if (*pDataSize != 0)
			reply_max += *pDataSize;
	}

	/* Sends the get-info, optional feedback chain shape, and output capacity. */
	vulkan_writer_init_for_object(&writer, &parameters->object);
	vulkan_command_begin(&writer, GPU_OP_GET_ENCODED_VIDEO_SESSION_PARAMETERS);
	vulkan_write_u64(&writer, owner->object.wire_id);
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pVideoSessionParametersInfo);
	if (pFeedbackInfo != NULL) {
		vulkan_write_u64(&writer, 1);
		video_encode_output_request(&writer, (VkBaseOutStructure *)pFeedbackInfo);
	} else {
		vulkan_write_u64(&writer, 0);
	}

	/* Sends the caller's buffer capacity and whether a buffer was provided. */
	vulkan_write_u64(&writer, capacity);
	vulkan_write_u32(&writer, has_data);
	status = vulkan_command_execute(owner->object.context, &writer, reply_max, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS && status != VK_INCOMPLETE) {
		status = vulkan_reply_finish(owner->object.context, &reader, status);
		return status;
	}

	/* Reads the optional feedback and encoded parameter bytes. */
	result = status;

	if (pFeedbackInfo != NULL) {
		/* Reads the optional filled output chain if present. */
	present = vulkan_reply_pointer(&reader);
		if (present)
			video_decode_output(&reader, (VkBaseOutStructure *)pFeedbackInfo);
		else
			reader.error = VK_ERROR_DEVICE_LOST;
	}

	written = vulkan_read_u64(&reader);
	if (pData != NULL && written != 0) {
		copy_size = (size_t)written;
		if (copy_size > *pDataSize) {
			reader.error = VK_ERROR_DEVICE_LOST;
		} else {
			vulkan_read_bytes(&reader, pData, copy_size);
		}
	}
	status = vulkan_reply_finish(owner->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS)
		return status;

	*pDataSize = (size_t)written;
	return result;
}

/*
 * Records the encode of one picture.
 */
VKAPI_ATTR void VKAPI_CALL
vkCmdEncodeVideoKHR(
	VkCommandBuffer commandBuffer,
	const VkVideoEncodeInfoKHR *pEncodeInfo)
{
	struct vulkan_writer writer;
	VkBool32 active;

	/* Keeps the first recording failure for vkEndCommandBuffer to report. */
	active = vulkan_command_record_begin(commandBuffer, &writer, GPU_OP_CMD_ENCODE_VIDEO);
	if (!active)
		return;

	/* Copies the bitstream destination, source picture, references, and codec info. */
	vulkan_write_u64(&writer, 1);
	video_encode_struct(&writer, (const VkBaseInStructure *)pEncodeInfo);
	vulkan_command_record_finish(commandBuffer, &writer);

	/* Succeeded: the command is recorded or its failure is kept by the command buffer. */
	return;
}

/* Checks that a profile is a video profile this library implements. */
static VkResult
video_profile_check(
	struct VkPhysicalDevice_T *physical,
	const VkVideoProfileInfoKHR *profile)
{
	const VkVideoDecodeH264ProfileInfoKHR *h264;
	const VkVideoEncodeH264ProfileInfoKHR *h264_enc;
	const VkVideoDecodeH265ProfileInfoKHR *h265;
	const VkVideoDecodeVP9ProfileInfoKHR *vp9;

	/* H.264, H.265 and VP9 decode and H.264 encode are the codec operations. */
	switch ((uint32_t)profile->videoCodecOperation) {
	case VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR:
		if ((physical->supported_extensions & VULKAN_DEVICE_VIDEO_DECODE_H264) == 0)
			return VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;
		break;
	case VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR:
		if ((physical->supported_extensions & VULKAN_DEVICE_VIDEO_DECODE_H265) == 0)
			return VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;
		break;
	case VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR:
		if ((physical->supported_extensions & VULKAN_DEVICE_VIDEO_DECODE_VP9) == 0)
			return VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;
		break;
	case VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR:
		if ((physical->supported_extensions & VULKAN_DEVICE_VIDEO_ENCODE_H264) == 0)
			return VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;
		break;
	default:
		return VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;
	}

	/* The codec takes 8-bit 4:2:0 pictures only. */
	if (profile->chromaSubsampling != VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR)
		return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;
	if (profile->lumaBitDepth != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR)
		return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;
	if (profile->chromaBitDepth != VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR)
		return VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR;

	/* An H.264 encode profile names its H.264 profile in a chained record. */
	if (profile->videoCodecOperation == VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR) {
		h264_enc = (const VkVideoEncodeH264ProfileInfoKHR *)video_find_input(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR);
		if (h264_enc == NULL)
			return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
		if (h264_enc->stdProfileIdc != STD_VIDEO_H264_PROFILE_IDC_BASELINE &&
		    h264_enc->stdProfileIdc != STD_VIDEO_H264_PROFILE_IDC_MAIN &&
		    h264_enc->stdProfileIdc != STD_VIDEO_H264_PROFILE_IDC_HIGH)
			return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;
		return VK_SUCCESS;
	}

	/* An H.265 profile names its H.265 profile in a chained record. */
	if (profile->videoCodecOperation == VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR) {
		h265 = (const VkVideoDecodeH265ProfileInfoKHR *)video_find_input(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR);
		if (h265 == NULL)
			return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;

		/* Main (8-bit 4:2:0 with the version 1 coding tools) is the H.265 profile the decoders take. */
		if (h265->stdProfileIdc != STD_VIDEO_H265_PROFILE_IDC_MAIN)
			return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;

		/* Succeeded: the H.265 profile is supported. */
		return VK_SUCCESS;
	}

	/* A VP9 profile names its VP9 profile in a chained record. */
	if (profile->videoCodecOperation == VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR) {
		vp9 = (const VkVideoDecodeVP9ProfileInfoKHR *)video_find_input(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR);
		if (vp9 == NULL)
			return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;

		/* Profile 0 (8-bit 4:2:0) is the VP9 profile the decoders take. */
		if (vp9->stdProfile != STD_VIDEO_VP9_PROFILE_0)
			return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;

		/* Succeeded: the VP9 profile is supported. */
		return VK_SUCCESS;
	}

	/* An H.264 profile names its H.264 profile and picture layout in a chained record. */
	h264 = (const VkVideoDecodeH264ProfileInfoKHR *)video_find_input(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR);
	if (h264 == NULL)
		return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;

	/* Interlaced pictures are not decoded. */
	if (h264->pictureLayout != VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR)
		return VK_ERROR_VIDEO_PICTURE_LAYOUT_NOT_SUPPORTED_KHR;

	/* Baseline, Main and High are the H.264 profiles the decoder takes. */
	if (h264->stdProfileIdc != STD_VIDEO_H264_PROFILE_IDC_BASELINE &&
	    h264->stdProfileIdc != STD_VIDEO_H264_PROFILE_IDC_MAIN &&
	    h264->stdProfileIdc != STD_VIDEO_H264_PROFILE_IDC_HIGH)
		return VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR;

	/* Succeeded: the profile is supported. */
	return VK_SUCCESS;
}

/* Finds the first record of one type in an input chain. */
static const VkBaseInStructure *
video_find_input(
	const void *chain,
	VkStructureType type)
{
	const VkBaseInStructure *record;

	/* Walks the chain in the caller's order. */
	for (record = chain; record != NULL; record = record->pNext) {
		/* The first record of the type is the one the call uses. */
		if (record->sType == type)
			return record;
	}

	/* The chain has no record of the type. */
	return NULL;
}

/* Tells whether the protocol carries an input record of this type. */
static VkBool32
video_known_input(
	VkStructureType type)
{
	/* Lists every video input record the renderer decodes. */
	switch ((uint32_t)type) {
	case VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_USAGE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR:
	case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR:
	case VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_UPDATE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PICTURE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PICTURE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_USAGE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_CREATE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_GET_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_LAYER_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_LAYER_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_GOP_REMAINING_FRAME_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PICTURE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_NALU_SLICE_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR:
	case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR:
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR:
		return VK_TRUE;
	default:
		break;
	}

	/* Any other record is skipped in a chain. */
	return VK_FALSE;
}

/* Encodes one input record: its type, its chain, then its fields. */
static void
video_encode_struct(
	struct vulkan_writer *writer,
	const VkBaseInStructure *record)
{
	/* The type tells the renderer which fields follow. */
	vulkan_write_u32(writer, (uint32_t)record->sType);

	/* The chain comes before the record's own fields. */
	video_encode_next(writer, record->pNext);

	/* The fields in declared order. */
	video_encode_fields(writer, record);

	/* Succeeded: the record is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the known records of a chain, each one link deeper than the last. */
static void
video_encode_next(
	struct vulkan_writer *writer,
	const void *chain)
{
	const VkBaseInStructure *record;
	VkBool32 known;

	/* Skips the records the protocol does not carry, as the renderer would not know them. */
	record = chain;
	while (record != NULL) {
		/* The first record the protocol carries is the next link. */
		known = video_known_input(record->sType);
		if (known)
			break;

		/* An unknown record contributes only its link to the next. */
		record = record->pNext;
	}

	/* The end of the chain is an absent link. */
	if (record == NULL) {
		vulkan_write_u64(writer, 0);
		return;
	}

	/* A present link carries the next known record, which carries the rest of the chain. */
	vulkan_write_u64(writer, 1);
	video_encode_struct(writer, record);

	/* Succeeded: the chain is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of one known input record in declared order. */
static void
video_encode_fields(
	struct vulkan_writer *writer,
	const VkBaseInStructure *record)
{
	const VkVideoProfileInfoKHR *profile;
	const VkVideoDecodeH264ProfileInfoKHR *h264_profile;
	const VkVideoDecodeUsageInfoKHR *usage;
	const VkVideoProfileListInfoKHR *list;
	const VkPhysicalDeviceVideoFormatInfoKHR *format;
	const VkBindVideoSessionMemoryInfoKHR *bind;
	const VkVideoSessionParametersCreateInfoKHR *parameters;
	const VkVideoDecodeH264SessionParametersCreateInfoKHR *h264_parameters;
	const VkVideoSessionParametersUpdateInfoKHR *update;
	const VkVideoDecodeH264DpbSlotInfoKHR *dpb;
	const VkVideoDecodeH265ProfileInfoKHR *h265_profile;
	const VkVideoDecodeH265SessionParametersCreateInfoKHR *h265_parameters;
	const VkVideoDecodeH265DpbSlotInfoKHR *h265_dpb;
	const VkVideoDecodeVP9ProfileInfoKHR *vp9_profile;
	const VkVideoEndCodingInfoKHR *end;
	const VkVideoCodingControlInfoKHR *control;
	const VkVideoEncodeUsageInfoKHR *encode_usage;
	const VkVideoEncodeH264ProfileInfoKHR *h264_encode_profile;
	const VkVideoEncodeH264SessionCreateInfoKHR *h264_encode_session;
	const VkVideoEncodeH264SessionParametersCreateInfoKHR *h264_encode_parameters;
	const VkVideoEncodeH264SessionParametersGetInfoKHR *h264_encode_get;
	const VkVideoEncodeQualityLevelInfoKHR *quality_level;
	const VkVideoEncodeRateControlLayerInfoKHR *rate_layer;
	const VkVideoEncodeH264RateControlInfoKHR *h264_rate_control;
	const VkVideoEncodeH264RateControlLayerInfoKHR *h264_rate_layer;
	const VkVideoEncodeH264GopRemainingFrameInfoKHR *h264_gop;
	const VkVideoEncodeH264DpbSlotInfoKHR *h264_encode_dpb;
	const VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR *phys_quality;
	const VkVideoEncodeSessionParametersGetInfoKHR *params_get;
	uint32_t index;

	/* Encodes each record type with the fields it declares. */
	switch ((uint32_t)record->sType) {
	case VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR:
		/* The codec operation, chroma subsampling and component depths. */
		profile = (const VkVideoProfileInfoKHR *)record;
		vulkan_write_u32(writer, (uint32_t)profile->videoCodecOperation);
		vulkan_write_u32(writer, profile->chromaSubsampling);
		vulkan_write_u32(writer, profile->lumaBitDepth);
		vulkan_write_u32(writer, profile->chromaBitDepth);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR:
		/* The H.264 profile and the picture layout. */
		h264_profile = (const VkVideoDecodeH264ProfileInfoKHR *)record;
		vulkan_write_u32(writer, (uint32_t)h264_profile->stdProfileIdc);
		vulkan_write_u32(writer, (uint32_t)h264_profile->pictureLayout);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_USAGE_INFO_KHR:
		/* The application's hints about how decoded pictures are used. */
		usage = (const VkVideoDecodeUsageInfoKHR *)record;
		vulkan_write_u32(writer, usage->videoUsageHints);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR:
		/* The count, then every profile as a record of its own. */
		list = (const VkVideoProfileListInfoKHR *)record;
		vulkan_write_u32(writer, list->profileCount);
		vulkan_write_u64(writer, list->profileCount);
		for (index = 0; index < list->profileCount; index++)
			video_encode_struct(writer, (const VkBaseInStructure *)&list->pProfiles[index]);
		break;
	case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR:
		/* The usage the queried pictures would have. */
		format = (const VkPhysicalDeviceVideoFormatInfoKHR *)record;
		vulkan_write_u32(writer, format->imageUsage);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR:
		/* The session's family, profile, formats and limits. */
		video_encode_session_create(writer, (const VkVideoSessionCreateInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR:
		/* The binding index and the memory range bound to it. */
		bind = (const VkBindVideoSessionMemoryInfoKHR *)record;
		vulkan_write_u32(writer, bind->memoryBindIndex);
		vulkan_encode_handle(writer, (uint64_t)(uintptr_t)bind->memory);
		vulkan_write_u64(writer, bind->memoryOffset);
		vulkan_write_u64(writer, bind->memorySize);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR:
		/* The flags, the template whose sets are copied, and the session. */
		parameters = (const VkVideoSessionParametersCreateInfoKHR *)record;
		vulkan_write_u32(writer, parameters->flags);
		vulkan_encode_handle(writer, (uint64_t)(uintptr_t)parameters->videoSessionParametersTemplate);
		vulkan_encode_handle(writer, (uint64_t)(uintptr_t)parameters->videoSession);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR:
		/* The capacity of the object, then the sets added at creation, if any. */
		h264_parameters = (const VkVideoDecodeH264SessionParametersCreateInfoKHR *)record;
		vulkan_write_u32(writer, h264_parameters->maxStdSPSCount);
		vulkan_write_u32(writer, h264_parameters->maxStdPPSCount);
		vulkan_write_pointer(writer, h264_parameters->pParametersAddInfo);
		if (h264_parameters->pParametersAddInfo != NULL)
			video_encode_struct(writer, (const VkBaseInStructure *)h264_parameters->pParametersAddInfo);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR:
		/* The sequence and picture parameter sets added. */
		video_encode_parameters_add(writer, (const VkVideoDecodeH264SessionParametersAddInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_UPDATE_INFO_KHR:
		/* The sequence number that orders the updates. */
		update = (const VkVideoSessionParametersUpdateInfoKHR *)record;
		vulkan_write_u32(writer, update->updateSequenceCount);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR:
		/* The session, the parameters and the pictures the scope binds. */
		video_encode_begin(writer, (const VkVideoBeginCodingInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR:
		/* The slot index and the picture it holds or is to hold. */
		video_encode_slot(writer, (const VkVideoReferenceSlotInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR:
		/* The image view and the coded area within it. */
		video_encode_resource(writer, (const VkVideoPictureResourceInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR:
		/* The H.264 reference information of the slot's picture. */
		dpb = (const VkVideoDecodeH264DpbSlotInfoKHR *)record;
		vulkan_write_pointer(writer, dpb->pStdReferenceInfo);
		if (dpb->pStdReferenceInfo != NULL)
			video_encode_std_reference(writer, dpb->pStdReferenceInfo);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR:
		/* The end flags, none of which are defined. */
		end = (const VkVideoEndCodingInfoKHR *)record;
		vulkan_write_u32(writer, end->flags);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR:
		/* The control flags, of which reset is the one used by decode. */
		control = (const VkVideoCodingControlInfoKHR *)record;
		vulkan_write_u32(writer, control->flags);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR:
		/* The bitstream range, the output picture and the reference pictures. */
		video_encode_decode(writer, (const VkVideoDecodeInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PICTURE_INFO_KHR:
		/* The H.264 picture information and the slice offsets. */
		video_encode_picture(writer, (const VkVideoDecodeH264PictureInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR:
		/* The H.265 profile; H.265 has no picture layout to name. */
		h265_profile = (const VkVideoDecodeH265ProfileInfoKHR *)record;
		vulkan_write_u32(writer, (uint32_t)h265_profile->stdProfileIdc);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR:
		/* The capacity of the object for each kind of set, then the sets added at creation, if any. */
		h265_parameters = (const VkVideoDecodeH265SessionParametersCreateInfoKHR *)record;
		vulkan_write_u32(writer, h265_parameters->maxStdVPSCount);
		vulkan_write_u32(writer, h265_parameters->maxStdSPSCount);
		vulkan_write_u32(writer, h265_parameters->maxStdPPSCount);
		vulkan_write_pointer(writer, h265_parameters->pParametersAddInfo);
		if (h265_parameters->pParametersAddInfo != NULL)
			video_encode_struct(writer, (const VkBaseInStructure *)h265_parameters->pParametersAddInfo);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR:
		/* The video, sequence and picture parameter sets added. */
		video_encode_h265_parameters_add(writer, (const VkVideoDecodeH265SessionParametersAddInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR:
		/* The H.265 reference information of the slot's picture. */
		h265_dpb = (const VkVideoDecodeH265DpbSlotInfoKHR *)record;
		vulkan_write_pointer(writer, h265_dpb->pStdReferenceInfo);
		if (h265_dpb->pStdReferenceInfo != NULL)
			video_encode_h265_std_reference(writer, h265_dpb->pStdReferenceInfo);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PICTURE_INFO_KHR:
		/* The H.265 picture information and the slice segment offsets. */
		video_encode_h265_picture(writer, (const VkVideoDecodeH265PictureInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR:
		/* The VP9 profile. */
		vp9_profile = (const VkVideoDecodeVP9ProfileInfoKHR *)record;
		vulkan_write_u32(writer, (uint32_t)vp9_profile->stdProfile);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR:
		/* The VP9 picture information, the reference slots and the header offsets. */
		video_encode_vp9_picture(writer, (const VkVideoDecodeVP9PictureInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_USAGE_INFO_KHR:
		/* The application's hints about how encoded streams are used. */
		encode_usage = (const VkVideoEncodeUsageInfoKHR *)record;
		vulkan_write_u32(writer, encode_usage->videoUsageHints);
		vulkan_write_u32(writer, encode_usage->videoContentHints);
		vulkan_write_u32(writer, (uint32_t)encode_usage->tuningMode);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR:
		/* The H.264 encode profile. */
		h264_encode_profile = (const VkVideoEncodeH264ProfileInfoKHR *)record;
		vulkan_write_u32(writer, (uint32_t)h264_encode_profile->stdProfileIdc);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_CREATE_INFO_KHR:
		/* Whether an upper H.264 level bound is named, and that level. */
		h264_encode_session = (const VkVideoEncodeH264SessionCreateInfoKHR *)record;
		vulkan_write_u32(writer, h264_encode_session->useMaxLevelIdc);
		vulkan_write_u32(writer, (uint32_t)h264_encode_session->maxLevelIdc);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR:
		/* The capacity of the object, then the sets added at creation, if any. */
		h264_encode_parameters = (const VkVideoEncodeH264SessionParametersCreateInfoKHR *)record;
		vulkan_write_u32(writer, h264_encode_parameters->maxStdSPSCount);
		vulkan_write_u32(writer, h264_encode_parameters->maxStdPPSCount);
		vulkan_write_pointer(writer, h264_encode_parameters->pParametersAddInfo);
		if (h264_encode_parameters->pParametersAddInfo != NULL)
			video_encode_struct(writer, (const VkBaseInStructure *)h264_encode_parameters->pParametersAddInfo);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR:
		/* The sequence and picture parameter sets added. */
		video_encode_h264_encode_parameters_add(writer, (const VkVideoEncodeH264SessionParametersAddInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_GET_INFO_KHR:
		/* Which H.264 parameter sets are requested. */
		h264_encode_get = (const VkVideoEncodeH264SessionParametersGetInfoKHR *)record;
		vulkan_write_u32(writer, h264_encode_get->writeStdSPS);
		vulkan_write_u32(writer, h264_encode_get->writeStdPPS);
		vulkan_write_u32(writer, h264_encode_get->stdSPSId);
		vulkan_write_u32(writer, h264_encode_get->stdPPSId);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR:
		/* The selected encode quality level. */
		quality_level = (const VkVideoEncodeQualityLevelInfoKHR *)record;
		vulkan_write_u32(writer, quality_level->qualityLevel);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR:
		/* The rate control mode, layers and VBV parameters. */
		video_encode_rate_control(writer, (const VkVideoEncodeRateControlInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_LAYER_INFO_KHR:
		/* The bitrate and frame rate of one rate control layer. */
		rate_layer = (const VkVideoEncodeRateControlLayerInfoKHR *)record;
		vulkan_write_u64(writer, rate_layer->averageBitrate);
		vulkan_write_u64(writer, rate_layer->maxBitrate);
		vulkan_write_u32(writer, rate_layer->frameRateNumerator);
		vulkan_write_u32(writer, rate_layer->frameRateDenominator);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_INFO_KHR:
		/* The H.264 GOP and rate control flags. */
		h264_rate_control = (const VkVideoEncodeH264RateControlInfoKHR *)record;
		vulkan_write_u32(writer, h264_rate_control->flags);
		vulkan_write_u32(writer, h264_rate_control->gopFrameCount);
		vulkan_write_u32(writer, h264_rate_control->idrPeriod);
		vulkan_write_u32(writer, h264_rate_control->consecutiveBFrameCount);
		vulkan_write_u32(writer, h264_rate_control->temporalLayerCount);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_LAYER_INFO_KHR:
		/* The H.264 QP bounds and frame size limits of one layer. */
		h264_rate_layer = (const VkVideoEncodeH264RateControlLayerInfoKHR *)record;
		vulkan_write_u32(writer, h264_rate_layer->useMinQp);
		vulkan_write_u32(writer, (uint32_t)(h264_rate_layer->minQp.qpI));
		vulkan_write_u32(writer, (uint32_t)(h264_rate_layer->minQp.qpP));
		vulkan_write_u32(writer, (uint32_t)(h264_rate_layer->minQp.qpB));
		vulkan_write_u32(writer, h264_rate_layer->useMaxQp);
		vulkan_write_u32(writer, (uint32_t)(h264_rate_layer->maxQp.qpI));
		vulkan_write_u32(writer, (uint32_t)(h264_rate_layer->maxQp.qpP));
		vulkan_write_u32(writer, (uint32_t)(h264_rate_layer->maxQp.qpB));
		vulkan_write_u32(writer, h264_rate_layer->useMaxFrameSize);
		vulkan_write_u32(writer, h264_rate_layer->maxFrameSize.frameISize);
		vulkan_write_u32(writer, h264_rate_layer->maxFrameSize.framePSize);
		vulkan_write_u32(writer, h264_rate_layer->maxFrameSize.frameBSize);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_GOP_REMAINING_FRAME_INFO_KHR:
		/* The remaining frames in the current GOP. */
		h264_gop = (const VkVideoEncodeH264GopRemainingFrameInfoKHR *)record;
		vulkan_write_u32(writer, h264_gop->useGopRemainingFrames);
		vulkan_write_u32(writer, h264_gop->gopRemainingI);
		vulkan_write_u32(writer, h264_gop->gopRemainingP);
		vulkan_write_u32(writer, h264_gop->gopRemainingB);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR:
		/* The destination bitstream buffer, source picture and reference pictures. */
		video_encode_encode(writer, (const VkVideoEncodeInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PICTURE_INFO_KHR:
		/* The H.264 encode picture information and slices. */
		video_encode_h264_encode_picture(writer, (const VkVideoEncodeH264PictureInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_NALU_SLICE_INFO_KHR:
		/* One H.264 encode slice entry. */
		video_encode_h264_encode_slice(writer, (const VkVideoEncodeH264NaluSliceInfoKHR *)record);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR:
		/* The H.264 encode reference information of the slot's picture. */
		h264_encode_dpb = (const VkVideoEncodeH264DpbSlotInfoKHR *)record;
		vulkan_write_pointer(writer, h264_encode_dpb->pStdReferenceInfo);
		if (h264_encode_dpb->pStdReferenceInfo != NULL)
			video_encode_h264_encode_std_reference(writer, h264_encode_dpb->pStdReferenceInfo);
		break;
	case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR:
		/* The profile and quality level queried. */
		phys_quality = (const VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR *)record;
		vulkan_write_pointer(writer, phys_quality->pVideoProfile);
		if (phys_quality->pVideoProfile != NULL)
			video_encode_struct(writer, (const VkBaseInStructure *)phys_quality->pVideoProfile);
		vulkan_write_u32(writer, phys_quality->qualityLevel);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR:
		/* The parameters object whose encoded parameter sets are read. */
		params_get = (const VkVideoEncodeSessionParametersGetInfoKHR *)record;
		vulkan_encode_handle(writer, (uint64_t)(uintptr_t)params_get->videoSessionParameters);
		break;
	default:
		/* Only known records reach here; another would have no defined fields. */
		writer->error = VK_ERROR_INITIALIZATION_FAILED;
		break;
	}

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of a video session's creation record. */
static void
video_encode_session_create(
	struct vulkan_writer *writer,
	const VkVideoSessionCreateInfoKHR *record)
{
	/* The family the session decodes on and its creation flags. */
	vulkan_write_u32(writer, record->queueFamilyIndex);
	vulkan_write_u32(writer, record->flags);

	/* The profile the session decodes. */
	vulkan_write_pointer(writer, record->pVideoProfile);
	if (record->pVideoProfile != NULL)
		video_encode_struct(writer, (const VkBaseInStructure *)record->pVideoProfile);

	/* The picture formats and the session's limits. */
	vulkan_write_u32(writer, (uint32_t)record->pictureFormat);
	vulkan_encode_VkExtent2D(writer, &record->maxCodedExtent);
	vulkan_write_u32(writer, (uint32_t)record->referencePictureFormat);
	vulkan_write_u32(writer, record->maxDpbSlots);
	vulkan_write_u32(writer, record->maxActiveReferencePictures);

	/* The name and version of the codec's standard header the application was built with. */
	vulkan_write_pointer(writer, record->pStdHeaderVersion);
	if (record->pStdHeaderVersion != NULL)
		vulkan_encode_VkExtensionProperties(writer, record->pStdHeaderVersion);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the parameter sets of one add record. */
static void
video_encode_parameters_add(
	struct vulkan_writer *writer,
	const VkVideoDecodeH264SessionParametersAddInfoKHR *record)
{
	uint32_t index;

	/* The sequence parameter sets, each a standard structure. */
	vulkan_write_u32(writer, record->stdSPSCount);
	vulkan_write_u64(writer, record->stdSPSCount);
	for (index = 0; index < record->stdSPSCount; index++)
		video_encode_sps(writer, &record->pStdSPSs[index]);

	/* The picture parameter sets, each a standard structure. */
	vulkan_write_u32(writer, record->stdPPSCount);
	vulkan_write_u64(writer, record->stdPPSCount);
	for (index = 0; index < record->stdPPSCount; index++)
		video_encode_pps(writer, &record->pStdPPSs[index]);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of a video coding scope's begin record. */
static void
video_encode_begin(
	struct vulkan_writer *writer,
	const VkVideoBeginCodingInfoKHR *record)
{
	uint32_t index;

	/* The flags, the session and the parameters the scope decodes with. */
	vulkan_write_u32(writer, record->flags);
	vulkan_encode_handle(writer, (uint64_t)(uintptr_t)record->videoSession);
	vulkan_encode_handle(writer, (uint64_t)(uintptr_t)record->videoSessionParameters);

	/*
	 * The bound pictures.  A slot with a picture binds it; a slot index of
	 * -1 with a picture binds a picture without a slot; a slot without a
	 * picture deactivates the slot.
	 */
	vulkan_write_u32(writer, record->referenceSlotCount);
	vulkan_write_u64(writer, record->referenceSlotCount);
	for (index = 0; index < record->referenceSlotCount; index++)
		video_encode_struct(writer, (const VkBaseInStructure *)&record->pReferenceSlots[index]);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of one reference slot record. */
static void
video_encode_slot(
	struct vulkan_writer *writer,
	const VkVideoReferenceSlotInfoKHR *record)
{
	/* The slot index, which is -1 for a picture without a slot. */
	vulkan_write_u32(writer, (uint32_t)record->slotIndex);

	/* The picture, whose absence deactivates the slot when given to a begin record. */
	vulkan_write_pointer(writer, record->pPictureResource);
	if (record->pPictureResource != NULL)
		video_encode_struct(writer, (const VkBaseInStructure *)record->pPictureResource);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of one picture resource record. */
static void
video_encode_resource(
	struct vulkan_writer *writer,
	const VkVideoPictureResourceInfoKHR *record)
{
	/* The coded area within the picture. */
	vulkan_encode_VkOffset2D(writer, &record->codedOffset);
	vulkan_encode_VkExtent2D(writer, &record->codedExtent);

	/* The layer and the view that hold the picture. */
	vulkan_write_u32(writer, record->baseArrayLayer);
	vulkan_encode_handle(writer, (uint64_t)(uintptr_t)record->imageViewBinding);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of one decode record. */
static void
video_encode_decode(
	struct vulkan_writer *writer,
	const VkVideoDecodeInfoKHR *record)
{
	uint32_t index;

	/* The flags and the bitstream range the picture is read from. */
	vulkan_write_u32(writer, record->flags);
	vulkan_encode_handle(writer, (uint64_t)(uintptr_t)record->srcBuffer);
	vulkan_write_u64(writer, record->srcBufferOffset);
	vulkan_write_u64(writer, record->srcBufferRange);

	/* The picture written, a record held by value. */
	video_encode_struct(writer, (const VkBaseInStructure *)&record->dstPictureResource);

	/* The slot the decoded picture becomes a reference in, if any. */
	vulkan_write_pointer(writer, record->pSetupReferenceSlot);
	if (record->pSetupReferenceSlot != NULL)
		video_encode_struct(writer, (const VkBaseInStructure *)record->pSetupReferenceSlot);

	/* The reference pictures the decode reads, each with its codec's reference information. */
	vulkan_write_u32(writer, record->referenceSlotCount);
	vulkan_write_u64(writer, record->referenceSlotCount);
	for (index = 0; index < record->referenceSlotCount; index++)
		video_encode_struct(writer, (const VkBaseInStructure *)&record->pReferenceSlots[index]);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of one H.264 picture record. */
static void
video_encode_picture(
	struct vulkan_writer *writer,
	const VkVideoDecodeH264PictureInfoKHR *record)
{
	uint32_t index;

	/* The H.264 picture information. */
	vulkan_write_pointer(writer, record->pStdPictureInfo);
	if (record->pStdPictureInfo != NULL)
		video_encode_std_picture(writer, record->pStdPictureInfo);

	/* The offset of each slice within the bitstream range. */
	vulkan_write_u32(writer, record->sliceCount);
	vulkan_write_u64(writer, record->sliceCount);
	for (index = 0; index < record->sliceCount; index++)
		vulkan_write_u32(writer, record->pSliceOffsets[index]);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes one H.264 sequence parameter set; its VUI is not sent. */
static void
video_encode_sps(
	struct vulkan_writer *writer,
	const StdVideoH264SequenceParameterSet *record)
{
	uint8_t index;

	/* The flags, profile, level and the sampling of the sequence. */
	vulkan_write_u32(writer, video_sps_flags(&record->flags));
	vulkan_write_u32(writer, (uint32_t)record->profile_idc);
	vulkan_write_u32(writer, (uint32_t)record->level_idc);
	vulkan_write_u32(writer, (uint32_t)record->chroma_format_idc);
	vulkan_write_u32(writer, record->seq_parameter_set_id);
	vulkan_write_u32(writer, record->bit_depth_luma_minus8);
	vulkan_write_u32(writer, record->bit_depth_chroma_minus8);

	/* The frame numbering and the picture order count rules. */
	vulkan_write_u32(writer, record->log2_max_frame_num_minus4);
	vulkan_write_u32(writer, (uint32_t)record->pic_order_cnt_type);
	vulkan_write_u32(writer, (uint32_t)record->offset_for_non_ref_pic);
	vulkan_write_u32(writer, (uint32_t)record->offset_for_top_to_bottom_field);
	vulkan_write_u32(writer, record->log2_max_pic_order_cnt_lsb_minus4);
	vulkan_write_u32(writer, record->num_ref_frames_in_pic_order_cnt_cycle);
	vulkan_write_u32(writer, record->max_num_ref_frames);
	vulkan_write_u32(writer, record->reserved1);

	/* The picture size in macroblocks and the cropping of the output. */
	vulkan_write_u32(writer, record->pic_width_in_mbs_minus1);
	vulkan_write_u32(writer, record->pic_height_in_map_units_minus1);
	vulkan_write_u32(writer, record->frame_crop_left_offset);
	vulkan_write_u32(writer, record->frame_crop_right_offset);
	vulkan_write_u32(writer, record->frame_crop_top_offset);
	vulkan_write_u32(writer, record->frame_crop_bottom_offset);
	vulkan_write_u32(writer, record->reserved2);

	/* The offsets of the picture order count cycle, one for each frame of it. */
	if (record->pOffsetForRefFrame == NULL) {
		vulkan_write_u64(writer, 0);
	} else {
		vulkan_write_u64(writer, record->num_ref_frames_in_pic_order_cnt_cycle);
		for (index = 0; index < record->num_ref_frames_in_pic_order_cnt_cycle; index++)
			vulkan_write_u32(writer, (uint32_t)record->pOffsetForRefFrame[index]);
	}

	/* The sequence's scaling lists, if it has its own. */
	vulkan_write_pointer(writer, record->pScalingLists);
	if (record->pScalingLists != NULL)
		video_encode_scaling(writer, record->pScalingLists);

	/* The VUI does not affect decoding and is never sent. */
	vulkan_write_u64(writer, 0);

	/* Succeeded: the set is encoded or the writer keeps its first error. */
	return;
}

/* Encodes one H.264 picture parameter set. */
static void
video_encode_pps(
	struct vulkan_writer *writer,
	const StdVideoH264PictureParameterSet *record)
{
	/* The flags and the key: the sequence and picture parameter set ids. */
	vulkan_write_u32(writer, video_pps_flags(&record->flags));
	vulkan_write_u32(writer, record->seq_parameter_set_id);
	vulkan_write_u32(writer, record->pic_parameter_set_id);

	/* The default reference counts and the weighted prediction mode. */
	vulkan_write_u32(writer, record->num_ref_idx_l0_default_active_minus1);
	vulkan_write_u32(writer, record->num_ref_idx_l1_default_active_minus1);
	vulkan_write_u32(writer, (uint32_t)record->weighted_bipred_idc);

	/* The signed quantizer offsets, each widened with its sign. */
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pic_init_qp_minus26);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pic_init_qs_minus26);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->chroma_qp_index_offset);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->second_chroma_qp_index_offset);

	/* The picture's scaling lists, if it has its own. */
	vulkan_write_pointer(writer, record->pScalingLists);
	if (record->pScalingLists != NULL)
		video_encode_scaling(writer, record->pScalingLists);

	/* Succeeded: the set is encoded or the writer keeps its first error. */
	return;
}

/* Encodes H.264 scaling lists, which stay in their zig-zag scan order. */
static void
video_encode_scaling(
	struct vulkan_writer *writer,
	const StdVideoH264ScalingLists *record)
{
	/* Which lists are present and which of those use the default matrix. */
	vulkan_write_u32(writer, record->scaling_list_present_mask);
	vulkan_write_u32(writer, record->use_default_scaling_matrix_mask);

	/* The six 4x4 lists of sixteen coefficients, list after list. */
	vulkan_write_u64(writer, sizeof(record->ScalingList4x4));
	vulkan_write_bytes(writer, record->ScalingList4x4, sizeof(record->ScalingList4x4));

	/* The six 8x8 lists of sixty-four coefficients, list after list. */
	vulkan_write_u64(writer, sizeof(record->ScalingList8x8));
	vulkan_write_bytes(writer, record->ScalingList8x8, sizeof(record->ScalingList8x8));

	/* Succeeded: the lists are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the H.264 information of the picture being decoded. */
static void
video_encode_std_picture(
	struct vulkan_writer *writer,
	const StdVideoDecodeH264PictureInfo *record)
{
	/* The flags and the parameter sets the picture uses. */
	vulkan_write_u32(writer, video_picture_flags(&record->flags));
	vulkan_write_u32(writer, record->seq_parameter_set_id);
	vulkan_write_u32(writer, record->pic_parameter_set_id);
	vulkan_write_u32(writer, record->reserved1);
	vulkan_write_u32(writer, record->reserved2);

	/* The frame number, the IDR picture id and the two field order counts. */
	vulkan_write_u32(writer, record->frame_num);
	vulkan_write_u32(writer, record->idr_pic_id);
	vulkan_write_u64(writer, STD_VIDEO_DECODE_H264_FIELD_ORDER_COUNT_LIST_SIZE);
	vulkan_write_u32(writer, (uint32_t)record->PicOrderCnt[0]);
	vulkan_write_u32(writer, (uint32_t)record->PicOrderCnt[1]);

	/* Succeeded: the information is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the H.264 information of one reference picture. */
static void
video_encode_std_reference(
	struct vulkan_writer *writer,
	const StdVideoDecodeH264ReferenceInfo *record)
{
	/* The flags and the frame number of the reference. */
	vulkan_write_u32(writer, video_reference_flags(&record->flags));
	vulkan_write_u32(writer, record->FrameNum);
	vulkan_write_u32(writer, record->reserved);

	/* The two field order counts. */
	vulkan_write_u64(writer, STD_VIDEO_DECODE_H264_FIELD_ORDER_COUNT_LIST_SIZE);
	vulkan_write_u32(writer, (uint32_t)record->PicOrderCnt[0]);
	vulkan_write_u32(writer, (uint32_t)record->PicOrderCnt[1]);

	/* Succeeded: the information is encoded or the writer keeps its first error. */
	return;
}

/* Packs the sequence parameter set flags, the first declared flag in bit 0. */
static uint32_t
video_sps_flags(
	const StdVideoH264SpsFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->constraint_set0_flag << 0;
	word |= (uint32_t)flags->constraint_set1_flag << 1;
	word |= (uint32_t)flags->constraint_set2_flag << 2;
	word |= (uint32_t)flags->constraint_set3_flag << 3;
	word |= (uint32_t)flags->constraint_set4_flag << 4;
	word |= (uint32_t)flags->constraint_set5_flag << 5;
	word |= (uint32_t)flags->direct_8x8_inference_flag << 6;
	word |= (uint32_t)flags->mb_adaptive_frame_field_flag << 7;
	word |= (uint32_t)flags->frame_mbs_only_flag << 8;
	word |= (uint32_t)flags->delta_pic_order_always_zero_flag << 9;
	word |= (uint32_t)flags->separate_colour_plane_flag << 10;
	word |= (uint32_t)flags->gaps_in_frame_num_value_allowed_flag << 11;
	word |= (uint32_t)flags->qpprime_y_zero_transform_bypass_flag << 12;
	word |= (uint32_t)flags->frame_cropping_flag << 13;
	word |= (uint32_t)flags->seq_scaling_matrix_present_flag << 14;
	word |= (uint32_t)flags->vui_parameters_present_flag << 15;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the picture parameter set flags, the first declared flag in bit 0. */
static uint32_t
video_pps_flags(
	const StdVideoH264PpsFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->transform_8x8_mode_flag << 0;
	word |= (uint32_t)flags->redundant_pic_cnt_present_flag << 1;
	word |= (uint32_t)flags->constrained_intra_pred_flag << 2;
	word |= (uint32_t)flags->deblocking_filter_control_present_flag << 3;
	word |= (uint32_t)flags->weighted_pred_flag << 4;
	word |= (uint32_t)flags->bottom_field_pic_order_in_frame_present_flag << 5;
	word |= (uint32_t)flags->entropy_coding_mode_flag << 6;
	word |= (uint32_t)flags->pic_scaling_matrix_present_flag << 7;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the decoded picture's flags, the first declared flag in bit 0. */
static uint32_t
video_picture_flags(
	const StdVideoDecodeH264PictureInfoFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->field_pic_flag << 0;
	word |= (uint32_t)flags->is_intra << 1;
	word |= (uint32_t)flags->IdrPicFlag << 2;
	word |= (uint32_t)flags->bottom_field_flag << 3;
	word |= (uint32_t)flags->is_reference << 4;
	word |= (uint32_t)flags->complementary_field_pair << 5;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs a reference picture's flags, the first declared flag in bit 0. */
static uint32_t
video_reference_flags(
	const StdVideoDecodeH264ReferenceInfoFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->top_field_flag << 0;
	word |= (uint32_t)flags->bottom_field_flag << 1;
	word |= (uint32_t)flags->used_for_long_term_reference << 2;
	word |= (uint32_t)flags->is_non_existing << 3;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Encodes the parameter sets of one H.265 add record. */
static void
video_encode_h265_parameters_add(
	struct vulkan_writer *writer,
	const VkVideoDecodeH265SessionParametersAddInfoKHR *record)
{
	uint32_t index;

	/* The video parameter sets, each a standard structure. */
	vulkan_write_u32(writer, record->stdVPSCount);
	vulkan_write_u64(writer, record->stdVPSCount);
	for (index = 0; index < record->stdVPSCount; index++)
		video_encode_h265_vps(writer, &record->pStdVPSs[index]);

	/* The sequence parameter sets, each a standard structure. */
	vulkan_write_u32(writer, record->stdSPSCount);
	vulkan_write_u64(writer, record->stdSPSCount);
	for (index = 0; index < record->stdSPSCount; index++)
		video_encode_h265_sps(writer, &record->pStdSPSs[index]);

	/* The picture parameter sets, each a standard structure. */
	vulkan_write_u32(writer, record->stdPPSCount);
	vulkan_write_u64(writer, record->stdPPSCount);
	for (index = 0; index < record->stdPPSCount; index++)
		video_encode_h265_pps(writer, &record->pStdPPSs[index]);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of one H.265 picture record. */
static void
video_encode_h265_picture(
	struct vulkan_writer *writer,
	const VkVideoDecodeH265PictureInfoKHR *record)
{
	/* The H.265 picture information. */
	vulkan_write_pointer(writer, record->pStdPictureInfo);
	if (record->pStdPictureInfo != NULL)
		video_encode_h265_std_picture(writer, record->pStdPictureInfo);

	/* The offset of each slice segment within the bitstream range. */
	vulkan_write_u32(writer, record->sliceSegmentCount);
	video_write_word_array(writer, record->pSliceSegmentOffsets, record->sliceSegmentCount);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes one H.265 video parameter set with the structures it points to. */
static void
video_encode_h265_vps(
	struct vulkan_writer *writer,
	const StdVideoH265VideoParameterSet *record)
{
	/* The flags, the key and the number of temporal sub-layers. */
	vulkan_write_u32(writer, video_h265_vps_flags(&record->flags));
	vulkan_write_u32(writer, record->vps_video_parameter_set_id);
	vulkan_write_u32(writer, record->vps_max_sub_layers_minus1);
	vulkan_write_u32(writer, record->reserved1);
	vulkan_write_u32(writer, record->reserved2);

	/* The timing of the sequence. */
	vulkan_write_u32(writer, record->vps_num_units_in_tick);
	vulkan_write_u32(writer, record->vps_time_scale);
	vulkan_write_u32(writer, record->vps_num_ticks_poc_diff_one_minus1);
	vulkan_write_u32(writer, record->reserved3);

	/* The buffering limits of each sub-layer. */
	vulkan_write_pointer(writer, record->pDecPicBufMgr);
	if (record->pDecPicBufMgr != NULL)
		video_encode_h265_dpb(writer, record->pDecPicBufMgr);

	/* The hypothetical reference decoder, whose sub-layer arrays have one entry for each sub-layer. */
	vulkan_write_pointer(writer, record->pHrdParameters);
	if (record->pHrdParameters != NULL)
		video_encode_h265_hrd(writer, record->pHrdParameters, (uint32_t)record->vps_max_sub_layers_minus1 + 1);

	/* The profile, tier and level. */
	vulkan_write_pointer(writer, record->pProfileTierLevel);
	if (record->pProfileTierLevel != NULL)
		video_encode_h265_ptl(writer, record->pProfileTierLevel);

	/* Succeeded: the set is encoded or the writer keeps its first error. */
	return;
}

/* Encodes one H.265 sequence parameter set with the structures it points to. */
static void
video_encode_h265_sps(
	struct vulkan_writer *writer,
	const StdVideoH265SequenceParameterSet *record)
{
	uint32_t index;

	/* The flags, the sampling and the picture size in luma samples. */
	vulkan_write_u32(writer, video_h265_sps_flags(&record->flags));
	vulkan_write_u32(writer, (uint32_t)record->chroma_format_idc);
	vulkan_write_u32(writer, record->pic_width_in_luma_samples);
	vulkan_write_u32(writer, record->pic_height_in_luma_samples);

	/* The key (the video and sequence parameter set ids), the sub-layers and the bit depths. */
	vulkan_write_u32(writer, record->sps_video_parameter_set_id);
	vulkan_write_u32(writer, record->sps_max_sub_layers_minus1);
	vulkan_write_u32(writer, record->sps_seq_parameter_set_id);
	vulkan_write_u32(writer, record->bit_depth_luma_minus8);
	vulkan_write_u32(writer, record->bit_depth_chroma_minus8);

	/* The order count size and the coding and transform block sizes. */
	vulkan_write_u32(writer, record->log2_max_pic_order_cnt_lsb_minus4);
	vulkan_write_u32(writer, record->log2_min_luma_coding_block_size_minus3);
	vulkan_write_u32(writer, record->log2_diff_max_min_luma_coding_block_size);
	vulkan_write_u32(writer, record->log2_min_luma_transform_block_size_minus2);
	vulkan_write_u32(writer, record->log2_diff_max_min_luma_transform_block_size);
	vulkan_write_u32(writer, record->max_transform_hierarchy_depth_inter);
	vulkan_write_u32(writer, record->max_transform_hierarchy_depth_intra);

	/* The counts of the reference picture sets the sequence signals. */
	vulkan_write_u32(writer, record->num_short_term_ref_pic_sets);
	vulkan_write_u32(writer, record->num_long_term_ref_pics_sps);

	/* The PCM sample depths and block sizes. */
	vulkan_write_u32(writer, record->pcm_sample_bit_depth_luma_minus1);
	vulkan_write_u32(writer, record->pcm_sample_bit_depth_chroma_minus1);
	vulkan_write_u32(writer, record->log2_min_pcm_luma_coding_block_size_minus3);
	vulkan_write_u32(writer, record->log2_diff_max_min_pcm_luma_coding_block_size);
	vulkan_write_u32(writer, record->reserved1);
	vulkan_write_u32(writer, record->reserved2);

	/* The screen content coding sizes. */
	vulkan_write_u32(writer, record->palette_max_size);
	vulkan_write_u32(writer, record->delta_palette_max_predictor_size);
	vulkan_write_u32(writer, record->motion_vector_resolution_control_idc);
	vulkan_write_u32(writer, record->sps_num_palette_predictor_initializers_minus1);

	/* The conformance window, the part of the coded picture that is output. */
	vulkan_write_u32(writer, record->conf_win_left_offset);
	vulkan_write_u32(writer, record->conf_win_right_offset);
	vulkan_write_u32(writer, record->conf_win_top_offset);
	vulkan_write_u32(writer, record->conf_win_bottom_offset);

	/* The profile, tier and level. */
	vulkan_write_pointer(writer, record->pProfileTierLevel);
	if (record->pProfileTierLevel != NULL)
		video_encode_h265_ptl(writer, record->pProfileTierLevel);

	/* The buffering limits of each sub-layer. */
	vulkan_write_pointer(writer, record->pDecPicBufMgr);
	if (record->pDecPicBufMgr != NULL)
		video_encode_h265_dpb(writer, record->pDecPicBufMgr);

	/* The sequence's scaling lists, if it has its own. */
	vulkan_write_pointer(writer, record->pScalingLists);
	if (record->pScalingLists != NULL)
		video_encode_h265_scaling(writer, record->pScalingLists);

	/* The short-term reference picture sets, num_short_term_ref_pic_sets of them. */
	vulkan_write_pointer(writer, record->pShortTermRefPicSet);
	if (record->pShortTermRefPicSet != NULL) {
		vulkan_write_u64(writer, record->num_short_term_ref_pic_sets);
		for (index = 0; index < record->num_short_term_ref_pic_sets; index++)
			video_encode_h265_short_term(writer, &record->pShortTermRefPicSet[index]);
	}

	/* The long-term reference pictures the sequence signals. */
	vulkan_write_pointer(writer, record->pLongTermRefPicsSps);
	if (record->pLongTermRefPicsSps != NULL)
		video_encode_h265_long_term(writer, record->pLongTermRefPicsSps);

	/* The VUI, whose HRD sub-layer arrays have one entry for each sub-layer. */
	vulkan_write_pointer(writer, record->pSequenceParameterSetVui);
	if (record->pSequenceParameterSetVui != NULL)
		video_encode_h265_vui(writer, record->pSequenceParameterSetVui, (uint32_t)record->sps_max_sub_layers_minus1 + 1);

	/* The palette predictor initializers of screen content coding. */
	vulkan_write_pointer(writer, record->pPredictorPaletteEntries);
	if (record->pPredictorPaletteEntries != NULL)
		video_encode_h265_palette(writer, record->pPredictorPaletteEntries);

	/* Succeeded: the set is encoded or the writer keeps its first error. */
	return;
}

/* Encodes one H.265 picture parameter set with the structures it points to. */
static void
video_encode_h265_pps(
	struct vulkan_writer *writer,
	const StdVideoH265PictureParameterSet *record)
{
	/* The flags and the key: the picture, sequence and video parameter set ids. */
	vulkan_write_u32(writer, video_h265_pps_flags(&record->flags));
	vulkan_write_u32(writer, record->pps_pic_parameter_set_id);
	vulkan_write_u32(writer, record->pps_seq_parameter_set_id);
	vulkan_write_u32(writer, record->sps_video_parameter_set_id);

	/* The slice header's extra bits and the default reference counts. */
	vulkan_write_u32(writer, record->num_extra_slice_header_bits);
	vulkan_write_u32(writer, record->num_ref_idx_l0_default_active_minus1);
	vulkan_write_u32(writer, record->num_ref_idx_l1_default_active_minus1);

	/* The quantizer and the deblocking offsets, the signed ones widened with their sign. */
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->init_qp_minus26);
	vulkan_write_u32(writer, record->diff_cu_qp_delta_depth);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pps_cb_qp_offset);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pps_cr_qp_offset);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pps_beta_offset_div2);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pps_tc_offset_div2);
	vulkan_write_u32(writer, record->log2_parallel_merge_level_minus2);

	/* The range extension's transform skip size and chroma offset lists, the offsets as signed bytes. */
	vulkan_write_u32(writer, record->log2_max_transform_skip_block_size_minus2);
	vulkan_write_u32(writer, record->diff_cu_chroma_qp_offset_depth);
	vulkan_write_u32(writer, record->chroma_qp_offset_list_len_minus1);
	vulkan_write_u64(writer, sizeof(record->cb_qp_offset_list));
	vulkan_write_bytes(writer, record->cb_qp_offset_list, sizeof(record->cb_qp_offset_list));
	vulkan_write_u64(writer, sizeof(record->cr_qp_offset_list));
	vulkan_write_bytes(writer, record->cr_qp_offset_list, sizeof(record->cr_qp_offset_list));
	vulkan_write_u32(writer, record->log2_sao_offset_scale_luma);
	vulkan_write_u32(writer, record->log2_sao_offset_scale_chroma);

	/* The screen content coding offsets and palette sizes. */
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pps_act_y_qp_offset_plus5);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pps_act_cb_qp_offset_plus5);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->pps_act_cr_qp_offset_plus3);
	vulkan_write_u32(writer, record->pps_num_palette_predictor_initializers);
	vulkan_write_u32(writer, record->luma_bit_depth_entry_minus8);
	vulkan_write_u32(writer, record->chroma_bit_depth_entry_minus8);

	/* The tiles: their numbers and, when not uniform, each column's width and row's height. */
	vulkan_write_u32(writer, record->num_tile_columns_minus1);
	vulkan_write_u32(writer, record->num_tile_rows_minus1);
	vulkan_write_u32(writer, record->reserved1);
	vulkan_write_u32(writer, record->reserved2);
	video_write_wide_array(writer, record->column_width_minus1, STD_VIDEO_H265_CHROMA_QP_OFFSET_TILE_COLS_LIST_SIZE);
	video_write_wide_array(writer, record->row_height_minus1, STD_VIDEO_H265_CHROMA_QP_OFFSET_TILE_ROWS_LIST_SIZE);
	vulkan_write_u32(writer, record->reserved3);

	/* The picture's scaling lists, if it has its own. */
	vulkan_write_pointer(writer, record->pScalingLists);
	if (record->pScalingLists != NULL)
		video_encode_h265_scaling(writer, record->pScalingLists);

	/* The palette predictor initializers of screen content coding. */
	vulkan_write_pointer(writer, record->pPredictorPaletteEntries);
	if (record->pPredictorPaletteEntries != NULL)
		video_encode_h265_palette(writer, record->pPredictorPaletteEntries);

	/* Succeeded: the set is encoded or the writer keeps its first error. */
	return;
}

/* Encodes an H.265 profile, tier and level. */
static void
video_encode_h265_ptl(
	struct vulkan_writer *writer,
	const StdVideoH265ProfileTierLevel *record)
{
	/* The tier and source flags, the profile and the level. */
	vulkan_write_u32(writer, video_h265_ptl_flags(&record->flags));
	vulkan_write_u32(writer, (uint32_t)record->general_profile_idc);
	vulkan_write_u32(writer, (uint32_t)record->general_level_idc);

	/* Succeeded: the structure is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the H.265 decoded picture buffer limits of each sub-layer. */
static void
video_encode_h265_dpb(
	struct vulkan_writer *writer,
	const StdVideoH265DecPicBufMgr *record)
{
	/* The latency, buffering and reordering limits, one entry for each possible sub-layer. */
	video_write_word_array(writer, record->max_latency_increase_plus1, STD_VIDEO_H265_SUBLAYERS_LIST_SIZE);
	vulkan_write_u64(writer, sizeof(record->max_dec_pic_buffering_minus1));
	vulkan_write_bytes(writer, record->max_dec_pic_buffering_minus1, sizeof(record->max_dec_pic_buffering_minus1));
	vulkan_write_u64(writer, sizeof(record->max_num_reorder_pics));
	vulkan_write_bytes(writer, record->max_num_reorder_pics, sizeof(record->max_num_reorder_pics));

	/* Succeeded: the structure is encoded or the writer keeps its first error. */
	return;
}

/*
 * Encodes H.265 HRD parameters; each sub-layer array has sub_layers
 * entries, the sub-layers of the parameter set that holds them.
 */
static void
video_encode_h265_hrd(
	struct vulkan_writer *writer,
	const StdVideoH265HrdParameters *record,
	uint32_t sub_layers)
{
	/*
	 * The one-bit flags as one word, then each of the three per-sub-layer
	 * flag masks as a word of its own.
	 */
	vulkan_write_u32(writer, video_h265_hrd_flags(&record->flags));
	vulkan_write_u32(writer, record->flags.fixed_pic_rate_general_flag);
	vulkan_write_u32(writer, record->flags.fixed_pic_rate_within_cvs_flag);
	vulkan_write_u32(writer, record->flags.low_delay_hrd_flag);

	/* The tick divisor and the lengths and scales of the timing and buffer fields. */
	vulkan_write_u32(writer, record->tick_divisor_minus2);
	vulkan_write_u32(writer, record->du_cpb_removal_delay_increment_length_minus1);
	vulkan_write_u32(writer, record->dpb_output_delay_du_length_minus1);
	vulkan_write_u32(writer, record->bit_rate_scale);
	vulkan_write_u32(writer, record->cpb_size_scale);
	vulkan_write_u32(writer, record->cpb_size_du_scale);
	vulkan_write_u32(writer, record->initial_cpb_removal_delay_length_minus1);
	vulkan_write_u32(writer, record->au_cpb_removal_delay_length_minus1);
	vulkan_write_u32(writer, record->dpb_output_delay_length_minus1);

	/* The buffer counts and picture durations of each possible sub-layer. */
	vulkan_write_u64(writer, sizeof(record->cpb_cnt_minus1));
	vulkan_write_bytes(writer, record->cpb_cnt_minus1, sizeof(record->cpb_cnt_minus1));
	video_write_wide_array(writer, record->elemental_duration_in_tc_minus1, STD_VIDEO_H265_SUBLAYERS_LIST_SIZE);
	video_write_wide_array(writer, record->reserved, 3);

	/* The NAL and VCL sub-layer parameters, each an array of one entry for each sub-layer. */
	vulkan_write_pointer(writer, record->pSubLayerHrdParametersNal);
	if (record->pSubLayerHrdParametersNal != NULL)
		video_encode_h265_sub_layers(writer, record->pSubLayerHrdParametersNal, sub_layers);
	vulkan_write_pointer(writer, record->pSubLayerHrdParametersVcl);
	if (record->pSubLayerHrdParametersVcl != NULL)
		video_encode_h265_sub_layers(writer, record->pSubLayerHrdParametersVcl, sub_layers);

	/* Succeeded: the structure is encoded or the writer keeps its first error. */
	return;
}

/* Encodes an array of H.265 sub-layer HRD parameters, one entry for each sub-layer. */
static void
video_encode_h265_sub_layers(
	struct vulkan_writer *writer,
	const StdVideoH265SubLayerHrdParameters *records,
	uint32_t sub_layers)
{
	uint32_t index;

	/* The count, then each sub-layer's rates and buffer sizes for every possible buffer. */
	vulkan_write_u64(writer, sub_layers);
	for (index = 0; index < sub_layers; index++) {
		video_write_word_array(writer, records[index].bit_rate_value_minus1, STD_VIDEO_H265_CPB_CNT_LIST_SIZE);
		video_write_word_array(writer, records[index].cpb_size_value_minus1, STD_VIDEO_H265_CPB_CNT_LIST_SIZE);
		video_write_word_array(writer, records[index].cpb_size_du_value_minus1, STD_VIDEO_H265_CPB_CNT_LIST_SIZE);
		video_write_word_array(writer, records[index].bit_rate_du_value_minus1, STD_VIDEO_H265_CPB_CNT_LIST_SIZE);
		vulkan_write_u32(writer, records[index].cbr_flag);
	}

	/* Succeeded: the array is encoded or the writer keeps its first error. */
	return;
}

/* Encodes H.265 scaling lists, each list in its up-right diagonal scan order. */
static void
video_encode_h265_scaling(
	struct vulkan_writer *writer,
	const StdVideoH265ScalingLists *record)
{
	/* The six 4x4, six 8x8, six 16x16 and two 32x32 lists, list after list. */
	vulkan_write_u64(writer, sizeof(record->ScalingList4x4));
	vulkan_write_bytes(writer, record->ScalingList4x4, sizeof(record->ScalingList4x4));
	vulkan_write_u64(writer, sizeof(record->ScalingList8x8));
	vulkan_write_bytes(writer, record->ScalingList8x8, sizeof(record->ScalingList8x8));
	vulkan_write_u64(writer, sizeof(record->ScalingList16x16));
	vulkan_write_bytes(writer, record->ScalingList16x16, sizeof(record->ScalingList16x16));
	vulkan_write_u64(writer, sizeof(record->ScalingList32x32));
	vulkan_write_bytes(writer, record->ScalingList32x32, sizeof(record->ScalingList32x32));

	/* The DC coefficients of the 16x16 and 32x32 lists. */
	vulkan_write_u64(writer, sizeof(record->ScalingListDCCoef16x16));
	vulkan_write_bytes(writer, record->ScalingListDCCoef16x16, sizeof(record->ScalingListDCCoef16x16));
	vulkan_write_u64(writer, sizeof(record->ScalingListDCCoef32x32));
	vulkan_write_bytes(writer, record->ScalingListDCCoef32x32, sizeof(record->ScalingListDCCoef32x32));

	/* Succeeded: the lists are encoded or the writer keeps its first error. */
	return;
}

/*
 * Encodes an H.265 VUI; the sub-layer arrays of its HRD parameters have
 * sub_layers entries, the sub-layers of its sequence parameter set.
 */
static void
video_encode_h265_vui(
	struct vulkan_writer *writer,
	const StdVideoH265SequenceParameterSetVui *record,
	uint32_t sub_layers)
{
	/* The flags and the sample aspect ratio. */
	vulkan_write_u32(writer, video_h265_vui_flags(&record->flags));
	vulkan_write_u32(writer, (uint32_t)record->aspect_ratio_idc);
	vulkan_write_u32(writer, record->sar_width);
	vulkan_write_u32(writer, record->sar_height);

	/* The video signal's format, colour description and chroma sample locations. */
	vulkan_write_u32(writer, record->video_format);
	vulkan_write_u32(writer, record->colour_primaries);
	vulkan_write_u32(writer, record->transfer_characteristics);
	vulkan_write_u32(writer, record->matrix_coeffs);
	vulkan_write_u32(writer, record->chroma_sample_loc_type_top_field);
	vulkan_write_u32(writer, record->chroma_sample_loc_type_bottom_field);
	vulkan_write_u32(writer, record->reserved1);
	vulkan_write_u32(writer, record->reserved2);

	/* The default display window. */
	vulkan_write_u32(writer, record->def_disp_win_left_offset);
	vulkan_write_u32(writer, record->def_disp_win_right_offset);
	vulkan_write_u32(writer, record->def_disp_win_top_offset);
	vulkan_write_u32(writer, record->def_disp_win_bottom_offset);

	/* The timing of the sequence. */
	vulkan_write_u32(writer, record->vui_num_units_in_tick);
	vulkan_write_u32(writer, record->vui_time_scale);
	vulkan_write_u32(writer, record->vui_num_ticks_poc_diff_one_minus1);

	/* The bitstream restrictions. */
	vulkan_write_u32(writer, record->min_spatial_segmentation_idc);
	vulkan_write_u32(writer, record->reserved3);
	vulkan_write_u32(writer, record->max_bytes_per_pic_denom);
	vulkan_write_u32(writer, record->max_bits_per_min_cu_denom);
	vulkan_write_u32(writer, record->log2_max_mv_length_horizontal);
	vulkan_write_u32(writer, record->log2_max_mv_length_vertical);

	/* The hypothetical reference decoder of the sequence. */
	vulkan_write_pointer(writer, record->pHrdParameters);
	if (record->pHrdParameters != NULL)
		video_encode_h265_hrd(writer, record->pHrdParameters, sub_layers);

	/* Succeeded: the structure is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the H.265 palette predictor initializers, component after component. */
static void
video_encode_h265_palette(
	struct vulkan_writer *writer,
	const StdVideoH265PredictorPaletteEntries *record)
{
	/* The three components' entries as one array of sixteen-bit values. */
	video_write_wide_array(writer, &record->PredictorPaletteEntries[0][0], STD_VIDEO_H265_PREDICTOR_PALETTE_COMPONENTS_LIST_SIZE * STD_VIDEO_H265_PREDICTOR_PALETTE_COMP_ENTRIES_LIST_SIZE);

	/* Succeeded: the structure is encoded or the writer keeps its first error. */
	return;
}

/* Encodes one H.265 short-term reference picture set of a sequence parameter set. */
static void
video_encode_h265_short_term(
	struct vulkan_writer *writer,
	const StdVideoH265ShortTermRefPicSet *record)
{
	/* The flags and the prediction from an earlier set. */
	vulkan_write_u32(writer, video_h265_short_term_flags(&record->flags));
	vulkan_write_u32(writer, record->delta_idx_minus1);
	vulkan_write_u32(writer, record->use_delta_flag);
	vulkan_write_u32(writer, record->abs_delta_rps_minus1);

	/* The used flags as bit masks, one bit for each picture of the set. */
	vulkan_write_u32(writer, record->used_by_curr_pic_flag);
	vulkan_write_u32(writer, record->used_by_curr_pic_s0_flag);
	vulkan_write_u32(writer, record->used_by_curr_pic_s1_flag);
	vulkan_write_u32(writer, record->reserved1);
	vulkan_write_u32(writer, record->reserved2);
	vulkan_write_u32(writer, record->reserved3);

	/* The pictures before and after the current one and their order count differences. */
	vulkan_write_u32(writer, record->num_negative_pics);
	vulkan_write_u32(writer, record->num_positive_pics);
	video_write_wide_array(writer, record->delta_poc_s0_minus1, STD_VIDEO_H265_MAX_DPB_SIZE);
	video_write_wide_array(writer, record->delta_poc_s1_minus1, STD_VIDEO_H265_MAX_DPB_SIZE);

	/* Succeeded: the set is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the long-term reference pictures an H.265 sequence parameter set signals. */
static void
video_encode_h265_long_term(
	struct vulkan_writer *writer,
	const StdVideoH265LongTermRefPicsSps *record)
{
	/* The used flags as a bit mask, then each picture's order count bits. */
	vulkan_write_u32(writer, record->used_by_curr_pic_lt_sps_flag);
	video_write_word_array(writer, record->lt_ref_pic_poc_lsb_sps, STD_VIDEO_H265_MAX_LONG_TERM_REF_PICS_SPS);

	/* Succeeded: the structure is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the H.265 information of the picture being decoded. */
static void
video_encode_h265_std_picture(
	struct vulkan_writer *writer,
	const StdVideoDecodeH265PictureInfo *record)
{
	/* The flags and the parameter sets the picture uses. */
	vulkan_write_u32(writer, video_h265_picture_flags(&record->flags));
	vulkan_write_u32(writer, record->sps_video_parameter_set_id);
	vulkan_write_u32(writer, record->pps_seq_parameter_set_id);
	vulkan_write_u32(writer, record->pps_pic_parameter_set_id);

	/* The size of the slice header's own short-term set and the picture's order count. */
	vulkan_write_u32(writer, record->NumDeltaPocsOfRefRpsIdx);
	vulkan_write_u32(writer, (uint32_t)record->PicOrderCntVal);
	vulkan_write_u32(writer, record->NumBitsForSTRefPicSetInSlice);
	vulkan_write_u32(writer, record->reserved);

	/* The DPB slots of the three reference picture sets the picture reads. */
	vulkan_write_u64(writer, sizeof(record->RefPicSetStCurrBefore));
	vulkan_write_bytes(writer, record->RefPicSetStCurrBefore, sizeof(record->RefPicSetStCurrBefore));
	vulkan_write_u64(writer, sizeof(record->RefPicSetStCurrAfter));
	vulkan_write_bytes(writer, record->RefPicSetStCurrAfter, sizeof(record->RefPicSetStCurrAfter));
	vulkan_write_u64(writer, sizeof(record->RefPicSetLtCurr));
	vulkan_write_bytes(writer, record->RefPicSetLtCurr, sizeof(record->RefPicSetLtCurr));

	/* Succeeded: the information is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the H.265 information of one reference picture. */
static void
video_encode_h265_std_reference(
	struct vulkan_writer *writer,
	const StdVideoDecodeH265ReferenceInfo *record)
{
	/* The flags and the order count of the reference. */
	vulkan_write_u32(writer, video_h265_reference_flags(&record->flags));
	vulkan_write_u32(writer, (uint32_t)record->PicOrderCntVal);

	/* Succeeded: the information is encoded or the writer keeps its first error. */
	return;
}

/* Encodes an array of sixteen-bit numbers: the count, then each number as a 32-bit word. */
static void
video_write_wide_array(
	struct vulkan_writer *writer,
	const uint16_t *elements,
	uint32_t count)
{
	uint32_t index;

	/* The count, then each element widened. */
	vulkan_write_u64(writer, count);
	for (index = 0; index < count; index++)
		vulkan_write_u32(writer, elements[index]);

	/* Succeeded: the array is encoded or the writer keeps its first error. */
	return;
}

/* Encodes an array of 32-bit numbers: the count, then each number. */
static void
video_write_word_array(
	struct vulkan_writer *writer,
	const uint32_t *elements,
	uint32_t count)
{
	uint32_t index;

	/* The count, then each element. */
	vulkan_write_u64(writer, count);
	for (index = 0; index < count; index++)
		vulkan_write_u32(writer, elements[index]);

	/* Succeeded: the array is encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of one VP9 picture record. */
static void
video_encode_vp9_picture(
	struct vulkan_writer *writer,
	const VkVideoDecodeVP9PictureInfoKHR *record)
{
	uint32_t index;

	/* The VP9 picture information. */
	vulkan_write_pointer(writer, record->pStdPictureInfo);
	if (record->pStdPictureInfo != NULL)
		video_encode_vp9_std_picture(writer, record->pStdPictureInfo);

	/* The DPB slot of the last, golden and altref reference, -1 for none. */
	for (index = 0; index < VK_MAX_VIDEO_VP9_REFERENCES_PER_FRAME_KHR; index++)
		vulkan_write_u32(writer, (uint32_t)record->referenceNameSlotIndices[index]);

	/* Where the two headers and the tiles start within the bitstream range. */
	vulkan_write_u32(writer, record->uncompressedHeaderOffset);
	vulkan_write_u32(writer, record->compressedHeaderOffset);
	vulkan_write_u32(writer, record->tilesOffset);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the VP9 information of the picture being decoded. */
static void
video_encode_vp9_std_picture(
	struct vulkan_writer *writer,
	const StdVideoDecodeVP9PictureInfo *record)
{
	/* The flags and the profile and type of the frame. */
	vulkan_write_u32(writer, video_vp9_picture_flags(&record->flags));
	vulkan_write_u32(writer, (uint32_t)record->profile);
	vulkan_write_u32(writer, (uint32_t)record->frame_type);

	/* The frame context, the references the picture refreshes and the filter. */
	vulkan_write_u32(writer, record->frame_context_idx);
	vulkan_write_u32(writer, record->reset_frame_context);
	vulkan_write_u32(writer, record->refresh_frame_flags);
	vulkan_write_u32(writer, record->ref_frame_sign_bias_mask);
	vulkan_write_u32(writer, (uint32_t)record->interpolation_filter);

	/* The quantizer and its three offsets, widened with their sign. */
	vulkan_write_u32(writer, record->base_q_idx);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->delta_q_y_dc);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->delta_q_uv_dc);
	vulkan_write_u32(writer, (uint32_t)(int32_t)record->delta_q_uv_ac);

	/* The tiles. */
	vulkan_write_u32(writer, record->tile_cols_log2);
	vulkan_write_u32(writer, record->tile_rows_log2);

	/* The color configuration, the loop filter and the segmentation, each if present. */
	vulkan_write_pointer(writer, record->pColorConfig);
	if (record->pColorConfig != NULL)
		video_encode_vp9_color(writer, record->pColorConfig);
	vulkan_write_pointer(writer, record->pLoopFilter);
	if (record->pLoopFilter != NULL)
		video_encode_vp9_filter(writer, record->pLoopFilter);
	vulkan_write_pointer(writer, record->pSegmentation);
	if (record->pSegmentation != NULL)
		video_encode_vp9_segmentation(writer, record->pSegmentation);

	/* Succeeded: the information is encoded or the writer keeps its first error. */
	return;
}

/* Encodes one VP9 color configuration. */
static void
video_encode_vp9_color(
	struct vulkan_writer *writer,
	const StdVideoVP9ColorConfig *record)
{
	/* The range, the depth, the chroma subsampling and the color space. */
	vulkan_write_u32(writer, video_vp9_color_flags(&record->flags));
	vulkan_write_u32(writer, record->BitDepth);
	vulkan_write_u32(writer, record->subsampling_x);
	vulkan_write_u32(writer, record->subsampling_y);
	vulkan_write_u32(writer, (uint32_t)record->color_space);

	/* Succeeded: the configuration is encoded or the writer keeps its first error. */
	return;
}

/* Encodes one VP9 loop filter record. */
static void
video_encode_vp9_filter(
	struct vulkan_writer *writer,
	const StdVideoVP9LoopFilter *record)
{
	uint32_t index;

	/* The delta flags, the level and the sharpness. */
	vulkan_write_u32(writer, video_vp9_filter_flags(&record->flags));
	vulkan_write_u32(writer, record->loop_filter_level);
	vulkan_write_u32(writer, record->loop_filter_sharpness);

	/* Which reference deltas this frame changes, then every current value. */
	vulkan_write_u32(writer, record->update_ref_delta);
	for (index = 0; index < STD_VIDEO_VP9_MAX_REF_FRAMES; index++)
		vulkan_write_u32(writer, (uint32_t)(int32_t)record->loop_filter_ref_deltas[index]);

	/* The same for the mode deltas. */
	vulkan_write_u32(writer, record->update_mode_delta);
	for (index = 0; index < STD_VIDEO_VP9_LOOP_FILTER_ADJUSTMENTS; index++)
		vulkan_write_u32(writer, (uint32_t)(int32_t)record->loop_filter_mode_deltas[index]);

	/* Succeeded: the record is encoded or the writer keeps its first error. */
	return;
}

/* Encodes one VP9 segmentation record. */
static void
video_encode_vp9_segmentation(
	struct vulkan_writer *writer,
	const StdVideoVP9Segmentation *record)
{
	uint32_t segment;
	uint32_t index;

	/* What this frame updates and how the values apply. */
	vulkan_write_u32(writer, video_vp9_segmentation_flags(&record->flags));

	/* The probabilities the segment map and its prediction are coded with. */
	for (index = 0; index < STD_VIDEO_VP9_MAX_SEGMENTATION_TREE_PROBS; index++)
		vulkan_write_u32(writer, record->segmentation_tree_probs[index]);
	for (index = 0; index < STD_VIDEO_VP9_MAX_SEGMENTATION_PRED_PROB; index++)
		vulkan_write_u32(writer, record->segmentation_pred_prob[index]);

	/* Which features each segment has. */
	for (segment = 0; segment < STD_VIDEO_VP9_MAX_SEGMENTS; segment++)
		vulkan_write_u32(writer, record->FeatureEnabled[segment]);

	/* The value of each feature of each segment, widened with its sign. */
	for (segment = 0; segment < STD_VIDEO_VP9_MAX_SEGMENTS; segment++) {
		for (index = 0; index < STD_VIDEO_VP9_SEG_LVL_MAX; index++)
			vulkan_write_u32(writer, (uint32_t)(int32_t)record->FeatureData[segment][index]);
	}

	/* Succeeded: the record is encoded or the writer keeps its first error. */
	return;
}

/* Packs the VP9 picture's flags, the first declared flag in bit 0. */
static uint32_t
video_vp9_picture_flags(
	const StdVideoDecodeVP9PictureInfoFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->error_resilient_mode << 0;
	word |= (uint32_t)flags->intra_only << 1;
	word |= (uint32_t)flags->allow_high_precision_mv << 2;
	word |= (uint32_t)flags->refresh_frame_context << 3;
	word |= (uint32_t)flags->frame_parallel_decoding_mode << 4;
	word |= (uint32_t)flags->segmentation_enabled << 5;
	word |= (uint32_t)flags->show_frame << 6;
	word |= (uint32_t)flags->UsePrevFrameMvs << 7;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the VP9 color configuration's flags, the first declared flag in bit 0. */
static uint32_t
video_vp9_color_flags(
	const StdVideoVP9ColorConfigFlags *flags)
{
	uint32_t word;

	/* The one flag is the full range of the samples. */
	word = 0;
	word |= (uint32_t)flags->color_range << 0;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the VP9 loop filter's flags, the first declared flag in bit 0. */
static uint32_t
video_vp9_filter_flags(
	const StdVideoVP9LoopFilterFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->loop_filter_delta_enabled << 0;
	word |= (uint32_t)flags->loop_filter_delta_update << 1;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the VP9 segmentation's flags, the first declared flag in bit 0. */
static uint32_t
video_vp9_segmentation_flags(
	const StdVideoVP9SegmentationFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->segmentation_update_map << 0;
	word |= (uint32_t)flags->segmentation_temporal_update << 1;
	word |= (uint32_t)flags->segmentation_update_data << 2;
	word |= (uint32_t)flags->segmentation_abs_or_delta_update << 3;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the H.265 video parameter set flags, the first declared flag in bit 0. */
static uint32_t
video_h265_vps_flags(
	const StdVideoH265VpsFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->vps_temporal_id_nesting_flag << 0;
	word |= (uint32_t)flags->vps_sub_layer_ordering_info_present_flag << 1;
	word |= (uint32_t)flags->vps_timing_info_present_flag << 2;
	word |= (uint32_t)flags->vps_poc_proportional_to_timing_flag << 3;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the H.265 profile, tier and level flags, the first declared flag in bit 0. */
static uint32_t
video_h265_ptl_flags(
	const StdVideoH265ProfileTierLevelFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->general_tier_flag << 0;
	word |= (uint32_t)flags->general_progressive_source_flag << 1;
	word |= (uint32_t)flags->general_interlaced_source_flag << 2;
	word |= (uint32_t)flags->general_non_packed_constraint_flag << 3;
	word |= (uint32_t)flags->general_frame_only_constraint_flag << 4;

	/* Succeeded: reports the packed word. */
	return word;
}

/*
 * Packs the one-bit H.265 HRD flags, the first declared flag in bit 0; the
 * three eight-bit per-sub-layer masks that follow them are sent as words of
 * their own.
 */
static uint32_t
video_h265_hrd_flags(
	const StdVideoH265HrdFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->nal_hrd_parameters_present_flag << 0;
	word |= (uint32_t)flags->vcl_hrd_parameters_present_flag << 1;
	word |= (uint32_t)flags->sub_pic_hrd_params_present_flag << 2;
	word |= (uint32_t)flags->sub_pic_cpb_params_in_pic_timing_sei_flag << 3;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the H.265 VUI flags, the first declared flag in bit 0. */
static uint32_t
video_h265_vui_flags(
	const StdVideoH265SpsVuiFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->aspect_ratio_info_present_flag << 0;
	word |= (uint32_t)flags->overscan_info_present_flag << 1;
	word |= (uint32_t)flags->overscan_appropriate_flag << 2;
	word |= (uint32_t)flags->video_signal_type_present_flag << 3;
	word |= (uint32_t)flags->video_full_range_flag << 4;
	word |= (uint32_t)flags->colour_description_present_flag << 5;
	word |= (uint32_t)flags->chroma_loc_info_present_flag << 6;
	word |= (uint32_t)flags->neutral_chroma_indication_flag << 7;
	word |= (uint32_t)flags->field_seq_flag << 8;
	word |= (uint32_t)flags->frame_field_info_present_flag << 9;
	word |= (uint32_t)flags->default_display_window_flag << 10;
	word |= (uint32_t)flags->vui_timing_info_present_flag << 11;
	word |= (uint32_t)flags->vui_poc_proportional_to_timing_flag << 12;
	word |= (uint32_t)flags->vui_hrd_parameters_present_flag << 13;
	word |= (uint32_t)flags->bitstream_restriction_flag << 14;
	word |= (uint32_t)flags->tiles_fixed_structure_flag << 15;
	word |= (uint32_t)flags->motion_vectors_over_pic_boundaries_flag << 16;
	word |= (uint32_t)flags->restricted_ref_pic_lists_flag << 17;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the H.265 sequence parameter set flags, the first declared flag in bit 0. */
static uint32_t
video_h265_sps_flags(
	const StdVideoH265SpsFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->sps_temporal_id_nesting_flag << 0;
	word |= (uint32_t)flags->separate_colour_plane_flag << 1;
	word |= (uint32_t)flags->conformance_window_flag << 2;
	word |= (uint32_t)flags->sps_sub_layer_ordering_info_present_flag << 3;
	word |= (uint32_t)flags->scaling_list_enabled_flag << 4;
	word |= (uint32_t)flags->sps_scaling_list_data_present_flag << 5;
	word |= (uint32_t)flags->amp_enabled_flag << 6;
	word |= (uint32_t)flags->sample_adaptive_offset_enabled_flag << 7;
	word |= (uint32_t)flags->pcm_enabled_flag << 8;
	word |= (uint32_t)flags->pcm_loop_filter_disabled_flag << 9;
	word |= (uint32_t)flags->long_term_ref_pics_present_flag << 10;
	word |= (uint32_t)flags->sps_temporal_mvp_enabled_flag << 11;
	word |= (uint32_t)flags->strong_intra_smoothing_enabled_flag << 12;
	word |= (uint32_t)flags->vui_parameters_present_flag << 13;
	word |= (uint32_t)flags->sps_extension_present_flag << 14;
	word |= (uint32_t)flags->sps_range_extension_flag << 15;
	word |= (uint32_t)flags->transform_skip_rotation_enabled_flag << 16;
	word |= (uint32_t)flags->transform_skip_context_enabled_flag << 17;
	word |= (uint32_t)flags->implicit_rdpcm_enabled_flag << 18;
	word |= (uint32_t)flags->explicit_rdpcm_enabled_flag << 19;
	word |= (uint32_t)flags->extended_precision_processing_flag << 20;
	word |= (uint32_t)flags->intra_smoothing_disabled_flag << 21;
	word |= (uint32_t)flags->high_precision_offsets_enabled_flag << 22;
	word |= (uint32_t)flags->persistent_rice_adaptation_enabled_flag << 23;
	word |= (uint32_t)flags->cabac_bypass_alignment_enabled_flag << 24;
	word |= (uint32_t)flags->sps_scc_extension_flag << 25;
	word |= (uint32_t)flags->sps_curr_pic_ref_enabled_flag << 26;
	word |= (uint32_t)flags->palette_mode_enabled_flag << 27;
	word |= (uint32_t)flags->sps_palette_predictor_initializers_present_flag << 28;
	word |= (uint32_t)flags->intra_boundary_filtering_disabled_flag << 29;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the H.265 short-term reference picture set flags, the first declared flag in bit 0. */
static uint32_t
video_h265_short_term_flags(
	const StdVideoH265ShortTermRefPicSetFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->inter_ref_pic_set_prediction_flag << 0;
	word |= (uint32_t)flags->delta_rps_sign << 1;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the H.265 picture parameter set flags, the first declared flag in bit 0. */
static uint32_t
video_h265_pps_flags(
	const StdVideoH265PpsFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->dependent_slice_segments_enabled_flag << 0;
	word |= (uint32_t)flags->output_flag_present_flag << 1;
	word |= (uint32_t)flags->sign_data_hiding_enabled_flag << 2;
	word |= (uint32_t)flags->cabac_init_present_flag << 3;
	word |= (uint32_t)flags->constrained_intra_pred_flag << 4;
	word |= (uint32_t)flags->transform_skip_enabled_flag << 5;
	word |= (uint32_t)flags->cu_qp_delta_enabled_flag << 6;
	word |= (uint32_t)flags->pps_slice_chroma_qp_offsets_present_flag << 7;
	word |= (uint32_t)flags->weighted_pred_flag << 8;
	word |= (uint32_t)flags->weighted_bipred_flag << 9;
	word |= (uint32_t)flags->transquant_bypass_enabled_flag << 10;
	word |= (uint32_t)flags->tiles_enabled_flag << 11;
	word |= (uint32_t)flags->entropy_coding_sync_enabled_flag << 12;
	word |= (uint32_t)flags->uniform_spacing_flag << 13;
	word |= (uint32_t)flags->loop_filter_across_tiles_enabled_flag << 14;
	word |= (uint32_t)flags->pps_loop_filter_across_slices_enabled_flag << 15;
	word |= (uint32_t)flags->deblocking_filter_control_present_flag << 16;
	word |= (uint32_t)flags->deblocking_filter_override_enabled_flag << 17;
	word |= (uint32_t)flags->pps_deblocking_filter_disabled_flag << 18;
	word |= (uint32_t)flags->pps_scaling_list_data_present_flag << 19;
	word |= (uint32_t)flags->lists_modification_present_flag << 20;
	word |= (uint32_t)flags->slice_segment_header_extension_present_flag << 21;
	word |= (uint32_t)flags->pps_extension_present_flag << 22;
	word |= (uint32_t)flags->cross_component_prediction_enabled_flag << 23;
	word |= (uint32_t)flags->chroma_qp_offset_list_enabled_flag << 24;
	word |= (uint32_t)flags->pps_curr_pic_ref_enabled_flag << 25;
	word |= (uint32_t)flags->residual_adaptive_colour_transform_enabled_flag << 26;
	word |= (uint32_t)flags->pps_slice_act_qp_offsets_present_flag << 27;
	word |= (uint32_t)flags->pps_palette_predictor_initializers_present_flag << 28;
	word |= (uint32_t)flags->monochrome_palette_flag << 29;
	word |= (uint32_t)flags->pps_range_extension_flag << 30;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs the H.265 decoded picture's flags, the first declared flag in bit 0. */
static uint32_t
video_h265_picture_flags(
	const StdVideoDecodeH265PictureInfoFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->IrapPicFlag << 0;
	word |= (uint32_t)flags->IdrPicFlag << 1;
	word |= (uint32_t)flags->IsReference << 2;
	word |= (uint32_t)flags->short_term_ref_pic_set_sps_flag << 3;

	/* Succeeded: reports the packed word. */
	return word;
}

/* Packs an H.265 reference picture's flags, the first declared flag in bit 0. */
static uint32_t
video_h265_reference_flags(
	const StdVideoDecodeH265ReferenceInfoFlags *flags)
{
	uint32_t word;

	/* Each one-bit field moves to its position in declaration order. */
	word = 0;
	word |= (uint32_t)flags->used_for_long_term_reference << 0;
	word |= (uint32_t)flags->unused_for_reference << 1;

	/* Succeeded: reports the packed word. */
	return word;
}

/*
 * Encodes the shape of an output record: its type and the types of the
 * records chained to it that the renderer can fill.
 */
static void
video_encode_output_request(
	struct vulkan_writer *writer,
	VkBaseOutStructure *record)
{
	VkBaseOutStructure *next;

	/* The record's own type. */
	vulkan_write_u32(writer, (uint32_t)record->sType);

	/* Finds the next chained record the renderer can fill; the others are skipped. */
	next = record->pNext;
	while (next != NULL &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_CAPABILITIES_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_FEEDBACK_INFO_KHR &&
	       next->sType != VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_FEEDBACK_INFO_KHR)
		next = next->pNext;

	/* The end of the chain is an absent link. */
	if (next == NULL) {
		vulkan_write_u64(writer, 0);
		return;
	}

	/* A present link carries the shape of the rest of the chain. */
	vulkan_write_u64(writer, 1);
	video_encode_output_request(writer, next);

	/* Succeeded: the shape is encoded or the writer keeps its first error. */
	return;
}

/* Decodes one output record whose type the reply repeats, chain first. */
static void
video_decode_output(
	struct vulkan_reader *reader,
	VkBaseOutStructure *record)
{
	uint32_t type;

	/* The reply names the record it answers, which must be this one. */
	type = vulkan_read_u32(reader);
	if (reader->error == VK_SUCCESS && type != (uint32_t)record->sType)
		reader->error = VK_ERROR_DEVICE_LOST;

	/* The records chained to this one, then its own fields. */
	video_decode_next(reader, record->pNext);
	video_decode_fields(reader, record);

	/* Succeeded: the record is filled or the reader keeps its first error. */
	return;
}

/* Decodes the chained output records of a reply into the caller's matching records. */
static void
video_decode_next(
	struct vulkan_reader *reader,
	VkBaseOutStructure *chain)
{
	VkBaseOutStructure *record;
	uint64_t present;
	uint32_t type;

	/* An absent link ends the chain. */
	present = vulkan_read_u64(reader);
	if (reader->error != VK_SUCCESS || present == 0)
		return;

	/* The answered record must be one the caller chained after this point. */
	type = vulkan_read_u32(reader);
	record = chain;
	while (record != NULL && (uint32_t)record->sType != type)
		record = record->pNext;

	/* A record the caller did not chain cannot be answered. */
	if (record == NULL) {
		reader->error = VK_ERROR_DEVICE_LOST;
		return;
	}

	/* The record's own chain, then its fields. */
	video_decode_next(reader, record->pNext);
	video_decode_fields(reader, record);

	/* Succeeded: the records are filled or the reader keeps its first error. */
	return;
}

/* Decodes the fields of one known output record, leaving its header untouched. */
static void
video_decode_fields(
	struct vulkan_reader *reader,
	VkBaseOutStructure *record)
{
	VkVideoCapabilitiesKHR *capabilities;
	VkVideoDecodeCapabilitiesKHR *decode;
	VkVideoDecodeH264CapabilitiesKHR *h264;
	VkVideoDecodeH265CapabilitiesKHR *h265;
	VkVideoDecodeVP9CapabilitiesKHR *vp9;
	VkVideoFormatPropertiesKHR *format;
	VkVideoSessionMemoryRequirementsKHR *binding;
	VkVideoEncodeCapabilitiesKHR *encode_caps;
	VkVideoEncodeH264CapabilitiesKHR *h264_encode_caps;
	VkVideoEncodeQualityLevelPropertiesKHR *quality_props;
	VkVideoEncodeH264QualityLevelPropertiesKHR *h264_quality_props;
	VkVideoEncodeSessionParametersFeedbackInfoKHR *params_fb;
	VkVideoEncodeH264SessionParametersFeedbackInfoKHR *h264_params_fb;

	/* A reply that already failed is not read further. */
	if (reader->error != VK_SUCCESS)
		return;

	/* Decodes each record type with the fields it declares. */
	switch ((uint32_t)record->sType) {
	case VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR:
		/* The general limits of a video profile. */
		capabilities = (VkVideoCapabilitiesKHR *)record;
		capabilities->flags = vulkan_read_u32(reader);
		capabilities->minBitstreamBufferOffsetAlignment = vulkan_read_u64(reader);
		capabilities->minBitstreamBufferSizeAlignment = vulkan_read_u64(reader);
		vulkan_decode_VkExtent2D(reader, &capabilities->pictureAccessGranularity);
		vulkan_decode_VkExtent2D(reader, &capabilities->minCodedExtent);
		vulkan_decode_VkExtent2D(reader, &capabilities->maxCodedExtent);
		capabilities->maxDpbSlots = vulkan_read_u32(reader);
		capabilities->maxActiveReferencePictures = vulkan_read_u32(reader);
		vulkan_decode_VkExtensionProperties(reader, &capabilities->stdHeaderVersion);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_CAPABILITIES_KHR:
		/* The decode flags, such as whether output and reference pictures coincide. */
		decode = (VkVideoDecodeCapabilitiesKHR *)record;
		decode->flags = vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR:
		/* The highest H.264 level and the field offset granularity. */
		h264 = (VkVideoDecodeH264CapabilitiesKHR *)record;
		h264->maxLevelIdc = (StdVideoH264LevelIdc)vulkan_read_u32(reader);
		vulkan_decode_VkOffset2D(reader, &h264->fieldOffsetGranularity);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_CAPABILITIES_KHR:
		/* The highest H.265 level the decoder takes. */
		h265 = (VkVideoDecodeH265CapabilitiesKHR *)record;
		h265->maxLevelIdc = (StdVideoH265LevelIdc)vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_CAPABILITIES_KHR:
		/* The highest VP9 level the decoder takes. */
		vp9 = (VkVideoDecodeVP9CapabilitiesKHR *)record;
		vp9->maxLevel = (StdVideoVP9Level)vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR:
		/* One format a profile decodes into and how its pictures may be created. */
		format = (VkVideoFormatPropertiesKHR *)record;
		format->format = (VkFormat)vulkan_read_u32(reader);
		vulkan_decode_VkComponentMapping(reader, &format->componentMapping);
		format->imageCreateFlags = vulkan_read_u32(reader);
		format->imageType = (VkImageType)vulkan_read_u32(reader);
		format->imageTiling = (VkImageTiling)vulkan_read_u32(reader);
		format->imageUsageFlags = vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR:
		/* One binding of a session and the memory it needs. */
		binding = (VkVideoSessionMemoryRequirementsKHR *)record;
		binding->memoryBindIndex = vulkan_read_u32(reader);
		vulkan_decode_VkMemoryRequirements(reader, &binding->memoryRequirements);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR:
		/* The general capabilities of a video encode profile. */
		encode_caps = (VkVideoEncodeCapabilitiesKHR *)record;
		encode_caps->flags = vulkan_read_u32(reader);
		encode_caps->rateControlModes = vulkan_read_u32(reader);
		encode_caps->maxRateControlLayers = vulkan_read_u32(reader);
		encode_caps->maxBitrate = vulkan_read_u64(reader);
		encode_caps->maxQualityLevels = vulkan_read_u32(reader);
		vulkan_decode_VkExtent2D(reader, &encode_caps->encodeInputPictureGranularity);
		encode_caps->supportedEncodeFeedbackFlags = vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_CAPABILITIES_KHR:
		/* The H.264 capabilities of a video encode profile. */
		h264_encode_caps = (VkVideoEncodeH264CapabilitiesKHR *)record;
		h264_encode_caps->flags = vulkan_read_u32(reader);
		h264_encode_caps->maxLevelIdc = (StdVideoH264LevelIdc)vulkan_read_u32(reader);
		h264_encode_caps->maxSliceCount = vulkan_read_u32(reader);
		h264_encode_caps->maxPPictureL0ReferenceCount = vulkan_read_u32(reader);
		h264_encode_caps->maxBPictureL0ReferenceCount = vulkan_read_u32(reader);
		h264_encode_caps->maxL1ReferenceCount = vulkan_read_u32(reader);
		h264_encode_caps->maxTemporalLayerCount = vulkan_read_u32(reader);
		h264_encode_caps->expectDyadicTemporalLayerPattern = (VkBool32)vulkan_read_u32(reader);
		h264_encode_caps->minQp = (int32_t)vulkan_read_u32(reader);
		h264_encode_caps->maxQp = (int32_t)vulkan_read_u32(reader);
		h264_encode_caps->prefersGopRemainingFrames = (VkBool32)vulkan_read_u32(reader);
		h264_encode_caps->requiresGopRemainingFrames = (VkBool32)vulkan_read_u32(reader);
		h264_encode_caps->stdSyntaxFlags = vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_PROPERTIES_KHR:
		/* The preferred rate control mode and layer count of one quality level. */
		quality_props = (VkVideoEncodeQualityLevelPropertiesKHR *)record;
		quality_props->preferredRateControlMode = (VkVideoEncodeRateControlModeFlagBitsKHR)vulkan_read_u32(reader);
		quality_props->preferredRateControlLayerCount = vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_QUALITY_LEVEL_PROPERTIES_KHR:
		/* The preferred H.264 encode settings of one quality level. */
		h264_quality_props = (VkVideoEncodeH264QualityLevelPropertiesKHR *)record;
		h264_quality_props->preferredRateControlFlags = vulkan_read_u32(reader);
		h264_quality_props->preferredGopFrameCount = vulkan_read_u32(reader);
		h264_quality_props->preferredIdrPeriod = vulkan_read_u32(reader);
		h264_quality_props->preferredConsecutiveBFrameCount = vulkan_read_u32(reader);
		h264_quality_props->preferredTemporalLayerCount = vulkan_read_u32(reader);
		h264_quality_props->preferredConstantQp.qpI = (int32_t)vulkan_read_u32(reader);
		h264_quality_props->preferredConstantQp.qpP = (int32_t)vulkan_read_u32(reader);
		h264_quality_props->preferredConstantQp.qpB = (int32_t)vulkan_read_u32(reader);
		h264_quality_props->preferredMaxL0ReferenceCount = vulkan_read_u32(reader);
		h264_quality_props->preferredMaxL1ReferenceCount = vulkan_read_u32(reader);
		h264_quality_props->preferredStdEntropyCodingModeFlag = (VkBool32)vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_FEEDBACK_INFO_KHR:
		/* Whether parameter sets had renderer overrides. */
		params_fb = (VkVideoEncodeSessionParametersFeedbackInfoKHR *)record;
		params_fb->hasOverrides = (VkBool32)vulkan_read_u32(reader);
		break;
	case VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_FEEDBACK_INFO_KHR:
		/* Whether H.264 SPS or PPS had renderer overrides. */
		h264_params_fb = (VkVideoEncodeH264SessionParametersFeedbackInfoKHR *)record;
		h264_params_fb->hasStdSPSOverrides = (VkBool32)vulkan_read_u32(reader);
		h264_params_fb->hasStdPPSOverrides = (VkBool32)vulkan_read_u32(reader);
		break;
	default:
		/* The renderer answered a record that was never asked for. */
		reader->error = VK_ERROR_DEVICE_LOST;
		break;
	}

	/* Succeeded: the record is filled or the reader keeps its first error. */
	return;
}

/* Reads the count of an enumeration reply, which is bounded by the request. */
static VkResult
video_enumeration_reply(
	struct vulkan_context *context,
	struct vulkan_reader *reader,
	uint32_t *count)
{
	VkBool32 present;
	uint64_t array_count;
	VkResult status;

	/* The count and the number of elements that follow must agree and fit. */
	present = vulkan_reply_pointer(reader);
	*count = vulkan_read_u32(reader);
	array_count = vulkan_read_u64(reader);
	if (present && (array_count != *count || *count > VIDEO_ENUMERATION_MAX))
		reader->error = VK_ERROR_DEVICE_LOST;

	/* A malformed count ends the reply and is terminal for the session. */
	if (reader->error != VK_SUCCESS) {
		status = vulkan_reply_finish(context, reader, VK_SUCCESS);
		return status;
	}

	/* Succeeded: the caller decodes exactly the counted elements. */
	return VK_SUCCESS;
}

/* Converts a parameters handle into its local record, or a null handle into NULL. */
static struct vulkan_video_parameters *
video_parameters_object(
	VkVideoSessionParametersKHR parameters)
{
	struct vulkan_object *object;

	/* Keeps the local pointer bits out of the protocol. */
	object = vulkan_nondispatchable_object((uint64_t)(uintptr_t)parameters);

	/* Succeeded: every parameters record begins with its common ownership object. */
	return (struct vulkan_video_parameters *)object;
}

/*
 * Adds the keys of an H.264 add record's parameter sets to a key set.
 *
 * A set whose id lies outside the H.264 range is refused.  When replace is
 * false, a set whose key is already present is refused as well (an update);
 * when it is true, such a set replaces the old one (a creation over a
 * template).  The refusal is VK_ERROR_INITIALIZATION_FAILED: the error made
 * for invalid parameter sets is a beta enumerant of video encode in the
 * pinned header.
 */
static VkResult
video_keys_add(
	struct vulkan_video_keys *keys,
	const VkVideoDecodeH264SessionParametersAddInfoKHR *add,
	VkBool32 replace)
{
	return video_keys_add_h264(keys, add->stdSPSCount, add->pStdSPSs, add->stdPPSCount, add->pStdPPSs, replace);
}

static VkResult
video_keys_add_h264(
	struct vulkan_video_keys *keys,
	uint32_t sps_count,
	const StdVideoH264SequenceParameterSet *spss,
	uint32_t pps_count,
	const StdVideoH264PictureParameterSet *ppss,
	VkBool32 replace)
{
	uint32_t index;
	uint32_t sps;
	uint32_t pps;
	VkResult status;

	/* Takes the key of every sequence parameter set, its seq_parameter_set_id. */
	for (index = 0; index < sps_count; index++) {
		sps = spss[index].seq_parameter_set_id;
		if (sps >= VIDEO_H264_SPS_IDS)
			return VK_ERROR_INITIALIZATION_FAILED;

		/* An update cannot add a set whose key the object already holds. */
		status = video_key_take(keys->sps, sps, replace);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Takes the key of every picture parameter set, the pair of its two ids. */
	for (index = 0; index < pps_count; index++) {
		sps = ppss[index].seq_parameter_set_id;
		pps = ppss[index].pic_parameter_set_id;
		if (sps >= VIDEO_H264_SPS_IDS)
			return VK_ERROR_INITIALIZATION_FAILED;

		/* An update cannot add a set whose key the object already holds. */
		status = video_key_take(keys->pps, sps * VIDEO_H264_PPS_IDS + pps, replace);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Succeeded: the key set holds every added key. */
	return VK_SUCCESS;
}

/*
 * Adds the keys of an H.265 add record's parameter sets to a key set.
 *
 * The key of a video parameter set is its id, that of a sequence parameter
 * set the pair of its video and sequence parameter set ids, and that of a
 * picture parameter set the triple of the video, sequence and picture
 * parameter set ids it names.  A set whose id lies outside the H.265 range
 * is refused; replace and the refusal are as for H.264.
 */
static VkResult
video_h265_keys_add(
	struct vulkan_video_keys *keys,
	const VkVideoDecodeH265SessionParametersAddInfoKHR *add,
	VkBool32 replace)
{
	uint32_t index;
	uint32_t vps;
	uint32_t sps;
	uint32_t pps;
	VkResult status;

	/* Takes the key of every video parameter set, its vps_video_parameter_set_id. */
	for (index = 0; index < add->stdVPSCount; index++) {
		vps = add->pStdVPSs[index].vps_video_parameter_set_id;
		if (vps >= VIDEO_H265_VPS_IDS)
			return VK_ERROR_INITIALIZATION_FAILED;

		/* An update cannot add a set whose key the object already holds. */
		status = video_key_take(keys->vps, vps, replace);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Takes the key of every sequence parameter set, the pair of its VPS and SPS ids. */
	for (index = 0; index < add->stdSPSCount; index++) {
		vps = add->pStdSPSs[index].sps_video_parameter_set_id;
		sps = add->pStdSPSs[index].sps_seq_parameter_set_id;
		if (vps >= VIDEO_H265_VPS_IDS)
			return VK_ERROR_INITIALIZATION_FAILED;
		if (sps >= VIDEO_H265_SPS_IDS)
			return VK_ERROR_INITIALIZATION_FAILED;

		/* An update cannot add a set whose key the object already holds. */
		status = video_key_take(keys->sps, vps * VIDEO_H265_SPS_IDS + sps, replace);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Takes the key of every picture parameter set, the triple of its VPS, SPS and PPS ids. */
	for (index = 0; index < add->stdPPSCount; index++) {
		vps = add->pStdPPSs[index].sps_video_parameter_set_id;
		sps = add->pStdPPSs[index].pps_seq_parameter_set_id;
		pps = add->pStdPPSs[index].pps_pic_parameter_set_id;
		if (vps >= VIDEO_H265_VPS_IDS)
			return VK_ERROR_INITIALIZATION_FAILED;
		if (sps >= VIDEO_H265_SPS_IDS)
			return VK_ERROR_INITIALIZATION_FAILED;
		if (pps >= VIDEO_H265_PPS_IDS)
			return VK_ERROR_INITIALIZATION_FAILED;

		/* An update cannot add a set whose key the object already holds. */
		status = video_key_take(keys->pps, (vps * VIDEO_H265_SPS_IDS + sps) * VIDEO_H265_PPS_IDS + pps, replace);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Succeeded: the key set holds every added key. */
	return VK_SUCCESS;
}

/*
 * Adds one key to a key set, refusing a key already present unless the new
 * set is to replace the old one.
 */
static VkResult
video_key_take(
	uint32_t *words,
	uint32_t index,
	VkBool32 replace)
{
	VkBool32 taken;

	/* An update cannot add a set whose key the object already holds. */
	taken = video_key_test(words, index);
	if (taken && !replace)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The object now holds a set under this key. */
	video_key_set(words, index);

	/* Succeeded: the key is present. */
	return VK_SUCCESS;
}

/* Tells whether one key is present in a key set. */
static VkBool32
video_key_test(
	const uint32_t *words,
	uint32_t index)
{
	/* Each key is one bit, thirty-two to a word. */
	if ((words[index / 32U] & (1U << (index % 32U))) != 0)
		return VK_TRUE;

	/* The key is absent. */
	return VK_FALSE;
}

/* Adds one key to a key set. */
static void
video_key_set(
	uint32_t *words,
	uint32_t index)
{
	/* Each key is one bit, thirty-two to a word. */
	words[index / 32U] |= 1U << (index % 32U);

	/* Succeeded: the key is present. */
	return;
}

/* Destroys a video session or parameters object on the renderer, then locally. */
static void
video_destroy(
	VkDevice device,
	uint64_t handle,
	uint32_t opcode,
	const VkAllocationCallbacks *allocator)
{
	struct VkDevice_T *owner;
	struct vulkan_object *object;
	VkResult status;

	/* A null handle has nothing to destroy. */
	owner = vulkan_device(device);
	object = vulkan_nondispatchable_object(handle);
	if (object == NULL)
		return;

	/* The destruction command and the final free both use the caller's callbacks. */
	if (allocator != NULL) {
		object->allocator.callbacks = *allocator;
		object->allocator.has_callbacks = VK_TRUE;
	}

	/*
	 * Withdraws the renderer object.  A destroy returns nothing, so a failure
	 * here is left for the session's next result-bearing call to report.
	 */
	status = vulkan_object_destroy_remote(owner, object, opcode);
	(void)status;
	vulkan_object_free(object);

	/* Succeeded: no public handle refers to the released record. */
	return;
}

/* Encodes the fields of one video encode record. */
static void
video_encode_encode(
	struct vulkan_writer *writer,
	const VkVideoEncodeInfoKHR *record)
{
	uint32_t index;

	/* The flags and destination bitstream range. */
	vulkan_write_u32(writer, record->flags);
	vulkan_encode_handle(writer, (uint64_t)(uintptr_t)record->dstBuffer);
	vulkan_write_u64(writer, record->dstBufferOffset);
	vulkan_write_u64(writer, record->dstBufferRange);

	/* The source picture resource, held by value. */
	video_encode_struct(writer, (const VkBaseInStructure *)&record->srcPictureResource);

	/* The setup reference slot for the reconstructed picture, if any. */
	vulkan_write_pointer(writer, record->pSetupReferenceSlot);
	if (record->pSetupReferenceSlot != NULL)
		video_encode_struct(writer, (const VkBaseInStructure *)record->pSetupReferenceSlot);

	/* The active reference slots read by the encode. */
	vulkan_write_u32(writer, record->referenceSlotCount);
	vulkan_write_u64(writer, record->referenceSlotCount);
	for (index = 0; index < record->referenceSlotCount; index++)
		video_encode_struct(writer, (const VkBaseInStructure *)&record->pReferenceSlots[index]);

	/* Preceding externally encoded bytes for rate control accounting. */
	vulkan_write_u32(writer, record->precedingExternallyEncodedBytes);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the H.264 parameter sets added at creation or update. */
static void
video_encode_h264_encode_parameters_add(
	struct vulkan_writer *writer,
	const VkVideoEncodeH264SessionParametersAddInfoKHR *record)
{
	uint32_t index;

	/* The sequence parameter sets. */
	vulkan_write_u32(writer, record->stdSPSCount);
	vulkan_write_u64(writer, record->stdSPSCount);
	for (index = 0; index < record->stdSPSCount; index++)
		video_encode_sps(writer, &record->pStdSPSs[index]);

	/* The picture parameter sets. */
	vulkan_write_u32(writer, record->stdPPSCount);
	vulkan_write_u64(writer, record->stdPPSCount);
	for (index = 0; index < record->stdPPSCount; index++)
		video_encode_pps(writer, &record->pStdPPSs[index]);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the fields of an H.264 encode picture record. */
static void
video_encode_h264_encode_picture(
	struct vulkan_writer *writer,
	const VkVideoEncodeH264PictureInfoKHR *record)
{
	uint32_t index;

	/* The slice entries of the picture. */
	vulkan_write_u32(writer, record->naluSliceEntryCount);
	vulkan_write_u64(writer, record->naluSliceEntryCount);
	for (index = 0; index < record->naluSliceEntryCount; index++)
		video_encode_struct(writer, (const VkBaseInStructure *)&record->pNaluSliceEntries[index]);

	/* The standard H.264 picture information. */
	vulkan_write_pointer(writer, record->pStdPictureInfo);
	if (record->pStdPictureInfo != NULL)
		video_encode_h264_encode_std_picture(writer, record->pStdPictureInfo);

	/* Whether to generate prefix NAL units. */
	vulkan_write_u32(writer, record->generatePrefixNalu);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes one H.264 encode slice entry. */
static void
video_encode_h264_encode_slice(
	struct vulkan_writer *writer,
	const VkVideoEncodeH264NaluSliceInfoKHR *record)
{
	/* The constant QP for CQP mode and the standard slice header. */
	vulkan_write_u32(writer, (uint32_t)(record->constantQp));
	vulkan_write_pointer(writer, record->pStdSliceHeader);
	if (record->pStdSliceHeader != NULL)
		video_encode_h264_encode_std_slice(writer, record->pStdSliceHeader);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the standard H.264 encode picture information. */
static void
video_encode_h264_encode_std_picture(
	struct vulkan_writer *writer,
	const StdVideoEncodeH264PictureInfo *record)
{
	/* The picture flags and parameter set ids. */
	vulkan_write_u32(writer, video_h264_encode_picture_flags(&record->flags));
	vulkan_write_u32(writer, record->seq_parameter_set_id);
	vulkan_write_u32(writer, record->pic_parameter_set_id);
	vulkan_write_u32(writer, record->idr_pic_id);
	vulkan_write_u32(writer, (uint32_t)record->primary_pic_type);
	vulkan_write_u32(writer, record->frame_num);
	vulkan_write_u32(writer, (uint32_t)(record->PicOrderCnt));
	vulkan_write_u32(writer, record->temporal_id);

	/* Reference list modifications and DPB marking operations, if present. */
	vulkan_write_pointer(writer, record->pRefLists);
	if (record->pRefLists != NULL)
		video_encode_h264_encode_ref_lists(writer, record->pRefLists);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the standard H.264 encode reference information of one DPB slot. */
static void
video_encode_h264_encode_std_reference(
	struct vulkan_writer *writer,
	const StdVideoEncodeH264ReferenceInfo *record)
{
	vulkan_write_u32(writer, video_h264_encode_reference_flags(&record->flags));
	vulkan_write_u32(writer, (uint32_t)record->primary_pic_type);
	vulkan_write_u32(writer, record->FrameNum);
	vulkan_write_u32(writer, (uint32_t)(record->PicOrderCnt));
	vulkan_write_u32(writer, record->long_term_pic_num);
	vulkan_write_u32(writer, record->long_term_frame_idx);
	vulkan_write_u32(writer, record->temporal_id);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the standard H.264 encode slice header. */
static void
video_encode_h264_encode_std_slice(
	struct vulkan_writer *writer,
	const StdVideoEncodeH264SliceHeader *record)
{
	/* The slice header flags, type, QP delta, and deblocking parameters. */
	vulkan_write_u32(writer, video_h264_encode_slice_flags(&record->flags));
	vulkan_write_u32(writer, record->first_mb_in_slice);
	vulkan_write_u32(writer, (uint32_t)record->slice_type);
	vulkan_write_u32(writer, (uint32_t)(record->slice_alpha_c0_offset_div2));
	vulkan_write_u32(writer, (uint32_t)(record->slice_beta_offset_div2));
	vulkan_write_u32(writer, (uint32_t)(record->slice_qp_delta));
	vulkan_write_u32(writer, (uint32_t)record->cabac_init_idc);
	vulkan_write_u32(writer, (uint32_t)record->disable_deblocking_filter_idc);
	vulkan_write_pointer(writer, record->pWeightTable);
	if (record->pWeightTable != NULL)
		video_encode_h264_encode_weight_table(writer, record->pWeightTable);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the standard H.264 encode reference lists and DPB marking operations. */
static void
video_encode_h264_encode_ref_lists(
	struct vulkan_writer *writer,
	const StdVideoEncodeH264ReferenceListsInfo *record)
{
	uint32_t index;

	/* Reference list flags, active counts, and initial lists. */
	vulkan_write_u32(writer, video_h264_encode_ref_lists_flags(&record->flags));
	vulkan_write_u32(writer, record->num_ref_idx_l0_active_minus1);
	vulkan_write_u32(writer, record->num_ref_idx_l1_active_minus1);
	vulkan_write_bytes(writer, record->RefPicList0, STD_VIDEO_H264_MAX_NUM_LIST_REF);
	vulkan_write_bytes(writer, record->RefPicList1, STD_VIDEO_H264_MAX_NUM_LIST_REF);

	/* L0 reference list modification operations. */
	vulkan_write_u32(writer, record->refList0ModOpCount);
	vulkan_write_u64(writer, record->refList0ModOpCount);
	for (index = 0; index < record->refList0ModOpCount; index++) {
		vulkan_write_u32(writer, (uint32_t)record->pRefList0ModOperations[index].modification_of_pic_nums_idc);
		vulkan_write_u32(writer, record->pRefList0ModOperations[index].abs_diff_pic_num_minus1);
		vulkan_write_u32(writer, record->pRefList0ModOperations[index].long_term_pic_num);
	}

	/* L1 reference list modification operations. */
	vulkan_write_u32(writer, record->refList1ModOpCount);
	vulkan_write_u64(writer, record->refList1ModOpCount);
	for (index = 0; index < record->refList1ModOpCount; index++) {
		vulkan_write_u32(writer, (uint32_t)record->pRefList1ModOperations[index].modification_of_pic_nums_idc);
		vulkan_write_u32(writer, record->pRefList1ModOperations[index].abs_diff_pic_num_minus1);
		vulkan_write_u32(writer, record->pRefList1ModOperations[index].long_term_pic_num);
	}

	/* Decoded reference picture marking operations. */
	vulkan_write_u32(writer, record->refPicMarkingOpCount);
	vulkan_write_u64(writer, record->refPicMarkingOpCount);
	for (index = 0; index < record->refPicMarkingOpCount; index++) {
		vulkan_write_u32(writer, (uint32_t)record->pRefPicMarkingOperations[index].memory_management_control_operation);
		vulkan_write_u32(writer, record->pRefPicMarkingOperations[index].difference_of_pic_nums_minus1);
		vulkan_write_u32(writer, record->pRefPicMarkingOperations[index].long_term_pic_num);
		vulkan_write_u32(writer, record->pRefPicMarkingOperations[index].long_term_frame_idx);
		vulkan_write_u32(writer, record->pRefPicMarkingOperations[index].max_long_term_frame_idx_plus1);
	}

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the standard H.264 weighted prediction table. */
static void
video_encode_h264_encode_weight_table(
	struct vulkan_writer *writer,
	const StdVideoEncodeH264WeightTable *record)
{
	uint32_t index;

	/* Luma and chroma weight flags, denominators, and per-reference entries. */
	vulkan_write_u32(writer, record->flags.luma_weight_l0_flag);
	vulkan_write_u32(writer, record->flags.chroma_weight_l0_flag);
	vulkan_write_u32(writer, record->flags.luma_weight_l1_flag);
	vulkan_write_u32(writer, record->flags.chroma_weight_l1_flag);
	vulkan_write_u32(writer, record->luma_log2_weight_denom);
	vulkan_write_u32(writer, record->chroma_log2_weight_denom);
	for (index = 0; index < STD_VIDEO_H264_MAX_NUM_LIST_REF; index++) {
		vulkan_write_u32(writer, (uint32_t)(record->luma_weight_l0[index]));
		vulkan_write_u32(writer, (uint32_t)(record->luma_offset_l0[index]));
		vulkan_write_u32(writer, (uint32_t)(record->chroma_weight_l0[index][0]));
		vulkan_write_u32(writer, (uint32_t)(record->chroma_weight_l0[index][1]));
		vulkan_write_u32(writer, (uint32_t)(record->chroma_offset_l0[index][0]));
		vulkan_write_u32(writer, (uint32_t)(record->chroma_offset_l0[index][1]));
		vulkan_write_u32(writer, (uint32_t)(record->luma_weight_l1[index]));
		vulkan_write_u32(writer, (uint32_t)(record->luma_offset_l1[index]));
		vulkan_write_u32(writer, (uint32_t)(record->chroma_weight_l1[index][0]));
		vulkan_write_u32(writer, (uint32_t)(record->chroma_weight_l1[index][1]));
		vulkan_write_u32(writer, (uint32_t)(record->chroma_offset_l1[index][0]));
		vulkan_write_u32(writer, (uint32_t)(record->chroma_offset_l1[index][1]));
	}

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Encodes the generic video encode rate control info and its layers. */
static void
video_encode_rate_control(
	struct vulkan_writer *writer,
	const VkVideoEncodeRateControlInfoKHR *record)
{
	uint32_t index;

	/* Rate control mode, layer array, and VBV buffer parameters. */
	vulkan_write_u32(writer, record->flags);
	vulkan_write_u32(writer, (uint32_t)record->rateControlMode);
	vulkan_write_u32(writer, record->layerCount);
	vulkan_write_u64(writer, record->layerCount);
	for (index = 0; index < record->layerCount; index++)
		video_encode_struct(writer, (const VkBaseInStructure *)&record->pLayers[index]);
	vulkan_write_u32(writer, record->virtualBufferSizeInMs);
	vulkan_write_u32(writer, record->initialVirtualBufferSizeInMs);

	/* Succeeded: the fields are encoded or the writer keeps its first error. */
	return;
}

/* Packs StdVideoEncodeH264PictureInfoFlags into one 32-bit word. */
static uint32_t
video_h264_encode_picture_flags(
	const StdVideoEncodeH264PictureInfoFlags *flags)
{
	uint32_t word;

	/* Pack each 1-bit flag in declared order. */
	word = 0;
	if (flags->IdrPicFlag)
		word |= 1U << 0;
	if (flags->is_reference)
		word |= 1U << 1;
	if (flags->no_output_of_prior_pics_flag)
		word |= 1U << 2;
	if (flags->long_term_reference_flag)
		word |= 1U << 3;
	if (flags->adaptive_ref_pic_marking_mode_flag)
		word |= 1U << 4;
	return word;
}

/* Packs StdVideoEncodeH264ReferenceInfoFlags into one 32-bit word. */
static uint32_t
video_h264_encode_reference_flags(
	const StdVideoEncodeH264ReferenceInfoFlags *flags)
{
	uint32_t word;

	/* Pack each 1-bit flag in declared order. */
	word = 0;
	if (flags->used_for_long_term_reference)
		word |= 1U << 0;
	return word;
}

/* Packs StdVideoEncodeH264SliceHeaderFlags into one 32-bit word. */
static uint32_t
video_h264_encode_slice_flags(
	const StdVideoEncodeH264SliceHeaderFlags *flags)
{
	uint32_t word;

	/* Pack each 1-bit flag in declared order. */
	word = 0;
	if (flags->direct_spatial_mv_pred_flag)
		word |= 1U << 0;
	if (flags->num_ref_idx_active_override_flag)
		word |= 1U << 1;
	return word;
}

/* Packs StdVideoEncodeH264ReferenceListsInfoFlags into one 32-bit word. */
static uint32_t
video_h264_encode_ref_lists_flags(
	const StdVideoEncodeH264ReferenceListsInfoFlags *flags)
{
	uint32_t word;

	/* Pack each 1-bit flag in declared order. */
	word = 0;
	if (flags->ref_pic_list_modification_flag_l0)
		word |= 1U << 0;
	if (flags->ref_pic_list_modification_flag_l1)
		word |= 1U << 1;
	return word;
}

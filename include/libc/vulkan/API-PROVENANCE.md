# Vulkan declaration provenance

These are public API declarations, not imported Vulkan implementation code.
They are generated from the pinned Khronos Vulkan XML API registries (`vk.xml`
and `video.xml`), which Khronos distributes under `Apache-2.0 OR MIT`.  zedBSD
selects the MIT license (`LICENSE-API`) for all declarations generated from
those registries.

Pinned registry inputs:

- Khronos Vulkan-Headers `v1.3.269` `registry/vk.xml`
  - URL: `https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v1.3.269/registry/vk.xml`
  - SHA-256: `a6ddf1e499b7f72b9a5a8fc67cf8bbf20f8fbefe408f2d6942182cb98065a430`
  - Copyright 2015–2023 The Khronos Group Inc.; license selected: MIT (`LICENSE-API`).
  - Generates: `vulkan_core.h`, `vulkan_external.h`, `vulkan_wayland.h`.
- Khronos Vulkan-Headers `v1.4.309` `registry/vk.xml`
  - URL: `https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v1.4.309/registry/vk.xml`
  - SHA-256: `1adbeb17c00be04771aac41bbb33850ff83c3503b42dcb2a25a96b4fd79c7e07`
  - Copyright 2015–2025 The Khronos Group Inc.; license selected: MIT (`LICENSE-API`).
  - Generates: `vulkan_core11.h`, `vulkan_core12.h`, `vulkan_video.h`,
    `vulkan_display_control.h`.
- Khronos Vulkan-Headers `v1.4.309` `registry/video.xml`
  - URL: `https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v1.4.309/registry/video.xml`
  - SHA-256: `2b3958236872b5f29e257302653678b2c93d71e855bd89ccbc16b0a86acfc04c`
  - Copyright 2021–2025 The Khronos Group Inc.; license selected: MIT (`LICENSE-API`).
  - Generates: `vk_video/vulkan_video_codecs_common.h`,
    `vk_video/vulkan_video_codec_h264std.h`,
    `vk_video/vulkan_video_codec_h264std_decode.h`,
    `vk_video/vulkan_video_codec_h264std_encode.h`,
    `vk_video/vulkan_video_codec_h265std.h`,
    `vk_video/vulkan_video_codec_h265std_decode.h`.
- Khronos Vulkan-Headers `v1.4.317` `registry/vk.xml`
  - URL: `https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v1.4.317/registry/vk.xml`
  - SHA-256: `2981b59a274eaa85adcb7deeeea52dae6af73c1f913e01e52f9ca62bf20bfc81`
  - Copyright 2015–2025 The Khronos Group Inc.; license selected: MIT (`LICENSE-API`).
  - Generates: the `VK_KHR_video_decode_vp9` block of `vulkan_video.h`.
- Khronos Vulkan-Headers `v1.4.317` `registry/video.xml`
  - URL: `https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/v1.4.317/registry/video.xml`
  - SHA-256: `6c2e54f08665e38101caeca53d95032657bb0f722c85693d8c406c14388114b4`
  - Copyright 2021–2025 The Khronos Group Inc.; license selected: MIT (`LICENSE-API`).
  - Generates: `vk_video/vulkan_video_codec_vp9std.h`,
    `vk_video/vulkan_video_codec_vp9std_decode.h`.

All 15 generated headers carry the zedBSD copyright block (Zlib for the zedBSD
selection and formatting) followed by the Khronos copyright notice and
`SPDX-License-Identifier: MIT`.  The independent generator
(`userland/desktop/libvulkan/tools/maintain-registry.py`), platform wrappers
(`vulkan.h`, `vk_platform.h`), and zedBSD-specific extension header
(`vulkan_zedbsd.h`) are Zlib.

`vulkan_core.h` exposes 137 Vulkan 1.0 commands and 18 Vulkan-1.0-era commands
from `VK_KHR_surface`, `VK_KHR_display`, `VK_KHR_swapchain`,
`VK_KHR_display_swapchain`, and `VK_KHR_incremental_present`.  Later
device-group swapchain commands and their structures are excluded.  Numeric
constants occurring in shared registry enum types remain available as
declaration data; they do not advertise corresponding runtime support.  There
are no `VK_VERSION_1_1`, `VK_VERSION_1_2` or `VK_VERSION_1_3` feature guards in
`vulkan_core.h`.  The library's extension enumeration and enabled feature
contract decide support.

No production build generates these headers.  From the repository root, an
intentional maintenance regeneration uses the independent Python tool:

```sh
/usr/bin/python3 -I userland/desktop/libvulkan/tools/maintain-registry.py \
  --registry-269 /path/to/vk-1.3.269.xml \
  --registry-309 /path/to/vk-1.4.309.xml \
  --video-309 /path/to/video-1.4.309.xml \
  --registry-317 /path/to/vk-1.4.317.xml \
  --video-317 /path/to/video-1.4.317.xml \
  --output include/libc/vulkan
```

The tool verifies the SHA-256 digests of all five XML inputs before writing
any output and emits deterministic output.  Its source is maintained in this
repository; no upstream generator or marshaler is copied.  Changing the
API-data revision or function set requires reviewing this record, the public
ABI and the supported runtime scope together.

## Wayland declaration addition

`vulkan_wayland.h` adds the two commands and the creation record of
`VK_KHR_wayland_surface`, revision 6, generated from the pinned `v1.3.269`
`vk.xml` under MIT.  The platform wrapper includes it when
`VK_USE_PLATFORM_WAYLAND_KHR` is defined; direct inclusion is also supported.

The core/direct-display selection remains 155 commands; the complete public
library now contains 157 commands.  The independent dispatch maintenance tool
reads the separate maintained Wayland header in addition to `vulkan_core.h`.
The extra private external-image/memory chain encoding is implementation code,
not a public advertisement of external-memory extensions or a guest blob-fd ABI.
The [official Wayland extension](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_wayland_surface.html)
requires MAILBOX support as well as the implemented FIFO path.

## External allocation and fence declarations

`vulkan_external.h` selects additional declaration data from the pinned
`v1.3.269` `vk.xml` via `tools/maintain-registry.py` under MIT.

The complete public command set is now 170: the existing 157 commands plus seven
`VK_KHR_get_physical_device_properties2` commands, one
`VK_KHR_external_memory_capabilities` command, two
`VK_KHR_external_memory_fd` commands, one
`VK_KHR_external_fence_capabilities` command, and two
`VK_KHR_external_fence_fd` commands.  `VK_KHR_external_memory` and
`VK_KHR_external_fence` contribute declarations and dependencies, but no commands.
Core Vulkan remains 1.0; adding these KHR entry points does not advertise 1.1.

The guest public handle type is `OPAQUE_FD`.  It retains a zedBSD kernel object
and does not expose a foreign handle or sync-file ABI.  The internal Venus
allocation export/import protocol remains a backend implementation detail.

Stock renderer contexts translate public OPAQUE memory to native BLOB_FD and
report only the native buffer/image profiles that actually support that type.
An optional paired proxy/server renderer negotiates native OPAQUE allocation
sharing through an exact 168-byte Venus capset: little-endian magic
`0x5a424453` at offset 160 and exactly flags `1` at offset 164.  Unknown lengths,
magic or flag bits retain the stock profile.  This is an isolated renderer
extension, not an upstream Venus capability or an additional Vulkan command.

A negotiated context uses native OPAQUE consistently for public allocation,
buffer/image creation and external capability queries.  Native OPAQUE blobs are
SHAREABLE; public host-visible allocations additionally request MAPPABLE.
Explicit private WSI images continue using native BLOB_FD with CROSS_DEVICE,
including on negotiated contexts.  No new Vulkan core version or dedicated
allocation extension is advertised.  Dedicated-only native profiles return no
external buffer capability and `VK_ERROR_FORMAT_NOT_SUPPORTED` for external
image queries.  Actual extension enumeration remains conditional on the
corresponding kernel capabilities.

Memory import checks immutable size, memory type, schema, native device UUID
and a stable zedBSD-specific driver UUID before publishing a new memory object.
The paired renderer also retains its native allocation size, memory type and
unmodified device/driver UUIDs with the host OPAQUE fd, checking those values
before native import.  A page-rounded native allocation keeps its original
public byte bounds after import.  Each host or guest import retains a distinct
owned reference; original allocation destruction does not consume exported fds.

Fence import/export advertises only reference-bearing OPAQUE_FD; SYNC_FD and
other handle types have zero external-fence capabilities and are rejected by
the import/export entry points.  Each export creates a close-on-exec descriptor.
Temporary import hides the permanent payload, and reset restores and unsignals
the permanent payload.  A shared successful signal requires actual native fence
completion, while producer loss terminates pending ownership with an error.

The [standard OPAQUE fence compatibility rules](https://docs.vulkan.org/refpages/latest/refpages/source/VkExternalFenceHandleTypeFlagBits.html)
require matching Vulkan device and driver UUIDs.  The present kernel fence
payload validates its immutable registered GPU identity and typed-handle ABI;
it does not carry or compare the two Vulkan UUID arrays.  Thus the currently
accepted one-native-GPU configuration has a checked kernel identity boundary,
while an additional defensive UUID check for multiple native physical devices
behind one kernel GPU remains outside this implementation.  Applications must
still satisfy the standard UUID compatibility requirement; this limitation
must not be described as an implemented fence UUID comparison.

`vkGetMemoryFdPropertiesKHR` has no valid OPAQUE_FD query:
[VUID-vkGetMemoryFdPropertiesKHR-handleType-00674](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetMemoryFdPropertiesKHR.html)
excludes that handle type.  The exported function therefore rejects the presently
unsupported query types; allocation import instead validates the immutable
exported size, memory type and UUID metadata.  Successful standard imports consume
their input descriptor, while failed imports leave it owned by the caller.

The expanded ABI fixture checks 148 structures, 942 fields and 2394 enum constants
against independently compiled ILP32/LP64 declarations.  The full 170-command
dispatch fixture checks extension gating against its independent command list.

## Memory-requirement and dedicated-allocation declarations

`vulkan_external.h` additionally selects `VK_KHR_get_memory_requirements2` and
`VK_KHR_dedicated_allocation` from the pinned `v1.3.269` `vk.xml` under MIT,
with the 1.1 structures they alias: `VkBufferMemoryRequirementsInfo2`,
`VkImageMemoryRequirementsInfo2`, `VkImageSparseMemoryRequirementsInfo2`,
`VkMemoryRequirements2`, `VkSparseImageMemoryRequirements2`,
`VkMemoryDedicatedRequirements` and `VkMemoryDedicatedAllocateInfo`.

The public command set is now 173: the three `VK_KHR_get_memory_requirements2`
commands (`vkGetBufferMemoryRequirements2KHR`, `vkGetImageMemoryRequirements2KHR`,
`vkGetImageSparseMemoryRequirements2KHR`).  `VK_KHR_dedicated_allocation` adds no
command.  `maintain-dispatch.noct` regenerated `dispatch-table.inc` and
`api-commands.tsv` with these records.  The three commands are answered in
the library from the 1.0 queries and need no wire identifier.  Core Vulkan
remains 1.0.

## The command numbers

The numbers of the Vulkan commands in the stream libvulkan submits are the zedBSD
GPU command protocol's, declared in `include/uapi/gpu-op.h` with zedBSD's own
names (`GPU_OP_CREATE_INSTANCE` and so on), which libvulkan, the i915 Vulkan
executor and `venus-frame` share.  Version 1 reuses the numbers of the Venus
protocol's wire format 1 (virglrenderer 1.1.0) for the same Vulkan commands, so
that a Venus renderer on a virtual machine's host accepts the stream; the file,
its names and later numbers are zedBSD's.  No virglrenderer file is read to make
it, and libvulkan no longer carries `opcodes.h` or `LICENSE-PROTOCOL`.

## Vulkan Video and synchronization2 declarations

`vulkan_video.h` selects declaration data for `VK_KHR_video_queue` (revision 8),
`VK_KHR_video_decode_queue` (8), `VK_KHR_video_decode_h264` (9),
`VK_KHR_video_decode_h265` (8), `VK_KHR_video_encode_queue` (12),
`VK_KHR_video_encode_h264` (14), and `VK_KHR_synchronization2` (1), together
with the Vulkan 1.3 types synchronization2's names alias (`VkFlags64`, the
stage and access flags and constants, `VkSubmitFlagBits`, the barrier,
dependency, submit and feature structures).  It is generated from the pinned
`v1.4.309` `vk.xml` by `tools/maintain-registry.py` under MIT, along with the
six `vk_video/` standard codec headers generated from `v1.4.309` `video.xml`
under MIT.  A small zedBSD compatibility block (`VK_KHR_video_encode_queue_ENUMS`)
at the end of `vulkan_video.h` provides the video-encode enumerant values not
present in the `v1.3.269` core enums when beta extensions are disabled.

`vulkan.h` includes `vulkan_video.h`.  The declarations do not advertise support:
libvulkan offers these extensions only on a backend whose capset declares video
decode or encode of the codec (a native renderer), and it names Vulkan 1.0 there,
which the registry's dependencies of these extensions do not allow.  The
libvulkan README lists every such point.

`tools/maintain-dispatch.noct` reads this header too: the video and
synchronization2 commands are included in the dispatch table
(`VK_KHR_video_decode_h265` and `VK_KHR_video_encode_h264` have no commands).
The video structures are encoded by hand in `userland/desktop/libvulkan/video.c`
(not by `tools/maintain-codec.noct`, whose input stays the core selection),
because their chains, their bit-field flags and the H.264 two-dimensional
scaling lists need rules of their own.

## VP9 decode declarations

`vulkan_video.h` also carries the declarations of `VK_KHR_video_decode_vp9`
(revision 1) from the pinned `v1.4.317` `vk.xml`, and `vk_video/` carries the
two VP9 standard headers from the pinned `v1.4.317` `video.xml`, both under
MIT.  The older registry revisions have no VP9, and the rest of the headers
stays at them.  The enumerant values the VP9 extension adds to existing
enumerations are not merged into those enumerations: a small compatibility
block (`VK_KHR_video_decode_vp9_ENUMS`) at the end of `vulkan_video.h` gives
them as macros with the registry's names, as for video encode.  The
declarations do not advertise support.

## Display-control and surface-counter declarations

`vulkan_display_control.h` selects the declaration data of
`VK_EXT_display_surface_counter` (revision 1), `VK_EXT_display_control`
(revision 1), and `VK_KHR_get_display_properties2` (revision 1) from the pinned
`v1.4.309` `vk.xml` via `tools/maintain-registry.py` under MIT.  The structure-type
values they use are already present in the core selection.

`vulkan.h` includes `vulkan_display_control.h`, and `tools/maintain-dispatch.noct`
reads it too: the five display-control and surface-counter commands
(`vkGetPhysicalDeviceSurfaceCapabilities2EXT`, `vkDisplayPowerControlEXT`,
`vkRegisterDeviceEventEXT`, `vkRegisterDisplayEventEXT`,
`vkGetSwapchainCounterEXT`) plus the four display-properties2 commands
(`vkGetPhysicalDeviceDisplayProperties2KHR`,
`vkGetPhysicalDeviceDisplayPlaneProperties2KHR`,
`vkGetDisplayModeProperties2KHR`, `vkGetDisplayPlaneCapabilities2KHR`) are in
the dispatch table.  The instance extensions are always offered; the device
extension only on a renderer whose node has the display, topology-event and
display-control capabilities.  Core Vulkan remains 1.0.

## Surface-capability and surface/swapchain maintenance declarations

`vulkan_external.h` additionally selects `VK_KHR_get_surface_capabilities2`
(revision 1), `VK_EXT_surface_maintenance1` (revision 1) and
`VK_EXT_swapchain_maintenance1` (revision 1) from the pinned `v1.3.269` `vk.xml`
via `tools/maintain-registry.py` under MIT.  The structure-type values and
`VK_SWAPCHAIN_CREATE_DEFERRED_MEMORY_ALLOCATION_BIT_EXT` are already present in
the core selection.

The three commands (`vkGetPhysicalDeviceSurfaceCapabilities2KHR`,
`vkGetPhysicalDeviceSurfaceFormats2KHR`, `vkReleaseSwapchainImagesEXT`) bring
the dispatch table from 197 to 200 records; `VK_EXT_surface_maintenance1` adds
no command.  `maintain-dispatch.noct` regenerated `dispatch-table.inc` and
`api-commands.tsv`; it also names a physical-device command of a device
extension `VULKAN_ENTRY_PHYSICAL`, which the maintained table already used for
the two video capability queries.  The instance extensions are always offered;
`VK_EXT_swapchain_maintenance1` is offered with `VK_KHR_swapchain` and needs
`VK_EXT_surface_maintenance1` and `VK_KHR_get_physical_device_properties2` on
the instance.  Core Vulkan remains 1.0.

## Vulkan 1.1 core declarations

`vulkan_core11.h` selects the `VK_VERSION_1_1` core declarations from the pinned
`v1.4.309` `vk.xml` via `tools/maintain-registry.py` under MIT.  It omits the
39 declarations already declared by `vulkan_external.h` (the external memory and
fence types, the properties2 and memory-requirements2 structures, and
`VK_LUID_SIZE`) and keeps the rest: `VK_VERSION_1_1`, `VK_API_VERSION_1_1`, the
two handles, 52 enumerations and structures, their flags types and aliases, the
28 function-pointer types and the 28 command prototypes.  The enumerations it
adds carry the enumerators of the 1.4.309 registry as shared registry enum data;
they do not advertise support.

`vulkan.h` includes `vulkan_core11.h` after `vulkan_core.h`.
`tools/maintain-dispatch.noct` reads it and gives each record the core version
it belongs to (`VULKAN_CORE_1_0` or `VULKAN_CORE_1_1`): the 28 commands bring
the dispatch table from 204 to 232 records.  A command of Vulkan 1.1 resolves
only where that version is in effect: through an instance whose application
asked for 1.1 or later (at most the library's version,
`vkEnumerateInstanceVersion`), and through a device whose physical device names
1.1 (`libvulkan/version.c` decides that from what the renderer reports).
`tools/maintain-codec.noct` encodes the chains of `VkDeviceCreateInfo` and
`VkRenderPassCreateInfo` through `core11.c`, which forwards the 1.1 feature
structures and the multiview record to a renderer that answers the Vulkan 1.1
queries.

## Vulkan 1.2 core declarations

`vulkan_core12.h` selects the `VK_VERSION_1_2` core declarations from the pinned
`v1.4.309` `vk.xml` via `tools/maintain-registry.py` under MIT.  It emits
`VK_VERSION_1_2`, `VK_API_VERSION_1_2`, the two size constants, 58 enumerations
and structures with their flags types and aliases, the 13 function-pointer types
and the 13 command prototypes.  The enumerations carry the enumerators of the
1.4.309 registry as shared registry enum data; they do not advertise support.

`vulkan.h` includes `vulkan_core12.h` after `vulkan_core11.h`.
`tools/maintain-dispatch.noct` reads it last and gives its commands the version
column `VULKAN_CORE_1_2`: the 13 commands bring the dispatch table from 232 to
245 records.  A command of Vulkan 1.2 resolves only where that version is in
effect, as for 1.1 (`libvulkan/version.c` decides a device's version).
`tools/maintain-resources.noct` no longer writes `vkCreateFramebuffer` and
`vkDestroyFramebuffer`: `resources.c` keeps an imageless framebuffer in the
library and makes the renderer's framebuffer of the views named when a render
pass begins (`tools/maintain-commands.noct` passes the command buffer to the
begin encoder for that).

## zedBSD's own declarations

`vulkan_zedbsd.h` declares zedBSD's own additions (Zlib); it is not a copy of
the Khronos registry.  `tools/maintain-dispatch.noct` reads it too: the four
commands of `VK_ZEDBSD_native_compute`, a device extension, bring the dispatch
table from 248 to 252 records.

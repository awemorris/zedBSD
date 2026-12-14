# GPU memory and sharing

Status: specification, experimental (GPU ABI version 1)

An open of a GPU node owns the memory objects it creates. This document covers
creating, copying, mapping and destroying them, and handing an allocation to
another open or another device. The rules shared by every request (framing,
open modes, concurrency, errors) are in [GPU device interface](gpu-interface.md);
fences and command streams are in
[Submission and synchronization](gpu-submission-and-sync.md); showing an
imported allocation is in [Display](gpu-display.md). Authoritative structures
are in [`gpu.h`](../../include/uapi/gpu.h),
[`gpu-scanout.h`](../../include/uapi/gpu-scanout.h) and
[`gpu-allocation.h`](../../include/uapi/gpu-allocation.h).

## Objects and lifetime

There are two kinds of memory object.

- A **storage resource** (`GPU_RESOURCE_CREATE`) is plain memory the program
  fills and reads with copy requests. It is the only kind `GPU_PRESENT` and the
  copying form of `GPU_DISPLAY_PRESENT` accept.
- A **blob** (`GPU_BLOB_CREATE`, `GPU_BLOB_CREATE_PLACED`) is memory the driver
  allocates for the renderer. It can be mapped and exported. It carries a
  `resource_id`, the number the renderer's command stream uses to name it, and
  may carry a `blob_id`, which tells the driver what the blob stands for. The
  kernel does not interpret `blob_id`: 0 asks for a blob of the program's own,
  a nonzero value names a device memory object the program set up through the
  command stream. Imported allocations also appear as blobs; an import of a
  foreign scanout image is a third kind meant only for display requests.

Whether a particular object can be read, written or mapped is the driver's
decision; the kernel does not check the kind for the copy and mapping requests.

**Handles.** Every object is named by a nonzero 64-bit handle, local to the open
file description (and so shared by `dup`, `fork` inheritance and descriptors
passed with `SCM_RIGHTS`). Handles come from one kernel counter and are never
reused, even when a creation fails. A zero, destroyed or foreign handle fails
with `EINVAL` and never reaches a driver. To use an object in another open, export
it; the importer then holds a resource of its own with its own handle.

**Ownership.** The open file description owns its objects, not the process or
thread. `GPU_RESOURCE_DESTROY` frees one at once, provided no mapping exists
(`EBUSY` otherwise) and waits, interruptibly, for a display request that is
using the resource at that moment. It does not look at submitted work that
refers to the object and does not wait for it. When the last reference to the
open goes, the kernel waits for the driver to finish the open's submitted work
and destroys what is left. A mapping counts as a reference: closing every
descriptor does not release the objects while a mapping exists.

**Limits.** `GPU_GET_INFO` reports `max_resources` and `max_resource_bytes`
(see the interface document). Created, blob and imported objects all count; a
request that would exceed either limit fails before the driver allocates
(`EINVAL` for a zero or oversized `bytes`, `ENOSPC` for the count). One
`GPU_RESOURCE_READ` or `GPU_RESOURCE_WRITE` moves at most `GPU_COPY_MAX` (65536)
bytes.

## Requests

**`GPU_RESOURCE_CREATE`** (open W, cap `RESOURCE`). Creates a storage resource of
`bytes`. `usage` must be `GPU_RESOURCE_USAGE_STORAGE` (the only value), `flags`
and `handle` zero on input. Returns `handle`.

**`GPU_RESOURCE_DESTROY`** (open W, no capability bit). Releases an object. It
is available on a node with `RESOURCE` or `BLOB`, and on a node that accepts
imported scanout images; otherwise `EOPNOTSUPP`. Descriptors exported from the
object are not revoked.

**`GPU_BLOB_CREATE`** (open W, cap `BLOB`, 40-byte structure). Creates a blob of
`bytes` and returns `handle` and `resource_id` (never zero on success). Flags:

| Flag | Value | Meaning |
| --- | ---: | --- |
| `GPU_BLOB_MAPPABLE` | 1 | The blob can be mapped. Some drivers refuse `GPU_RESOURCE_MAP` for a blob created without it; others map any blob whose memory the processor can reach. |
| `GPU_BLOB_SHAREABLE` | 2 | The blob is to be exported. Needs `SHARE` or `ALLOCATION_SHARE` (`EOPNOTSUPP` otherwise). Some drivers (Venus, bcm2711) refuse export without it. |
| `GPU_BLOB_CROSS_DEVICE` | 4 | The export is meant for another device. Valid only with `SHAREABLE`. The kernel does not read it on export or import; the Venus driver refuses an image export of a blob created without it unless its host reports that it scans out. |
| `GPU_BLOB_HOST` | 8 | Only the CPU touches the blob (through its mapping and the renderer's decoder in the kernel), never GPU work, a display or another device. Cannot combine with `SHAREABLE` or `CROSS_DEVICE`. A node without `GPU_CAP_HOST_BLOB` clears the flag (it reads back clear), so asking is always safe; a node with it may back the blob with cached system memory. |

Unknown bits, `handle` or `resource_id` nonzero on input, and the combinations
above fail with `EINVAL`.

**`GPU_BLOB_CREATE_PLACED`** (open W, cap `BLOB`, 64-byte structure). Like
`GPU_BLOB_CREATE`, followed by a `struct gpu_placement` that states physical
conditions on the backing memory; the nested blob's `size` field holds 64. The
conditions are requirements, never hints: `GPU_PLACEMENT_DMA32` (32-bit DMA
addressable), `GPU_PLACEMENT_CONTIGUOUS` (one physically contiguous run),
`GPU_PLACEMENT_COHERENT` (coherent with CPU caches), `max_dma_address`
(inclusive, 0 for no limit), `alignment` (0 or 1 for none, otherwise a power of
two). A node that cannot establish a condition fails with `ENOTSUP` and leaves
nothing behind; a request with no condition uses the ordinary allocator. The
placed allocator exists on the powervr render node and on the bcm2711 render
and display nodes; those refuse `COHERENT`, and the bcm2711 nodes refuse an
alignment above 1 GiB.

**`GPU_RESOURCE_READ` / `GPU_RESOURCE_WRITE`** (open R / W, cap `TRANSFER`). Copy
`bytes` (1 to `GPU_COPY_MAX`) between the resource at `offset` and the caller's
memory at `address`; the range must lie inside the resource and `reserved`
must be zero. A read fills a private buffer and copies out only after the
driver succeeds; a write copies the caller's bytes first, so the driver never
sees caller memory, and a failed write leaves the range undefined. The
requests do not wait for submitted work: a program that needs earlier results
waits for their completion first. The driver refuses memory the CPU cannot
reach.

**`GPU_DEVICE_QUERY`** (no open mode, no capability). Reports `device_id`,
`companion_id` and `roles` of the node; only `version` and `size` are inputs. The
kernel derives roles from `COMMAND` (render) and `DISPLAY` (display) unless the
driver describes the node itself. It works on a display-only node.

**`GPU_IMAGE_LAYOUTS`** (no open mode, no capability). Asks which image layouts
the device offers for an image of a format and size, fastest first. Inputs:
`format`, `width`, `height`, `uses` (every listed layout must have all of them)
and `display_id` (0 unless `GPU_LAYOUT_SCANOUT` is asked, which needs a display);
`count` and the entries must be zero. Each answer entry gives `tiling`,
`parameter` and `flags` (`GPU_LAYOUT_RENDER`, `SAMPLE`, `SCANOUT`, `SHARE`), at
most `GPU_IMAGE_LAYOUTS_MAX` (16). A device that names no layouts answers linear
rows with the uses its capabilities give. The nvrtx driver names its own
(NVIDIA block linear, `GPU_IMAGE_NV_BLOCK_LINEAR`); the i915 driver offers NV12 in
`GPU_IMAGE_INTEL_TILE_Y` (with the video decoder's CbCr offset) and then linear
rows, and answers RGB exactly as a device without layouts does (linear rows), so
a swapchain's choice of layout is the same on it. The xe driver offers NV12
the same way in `GPU_IMAGE_INTEL_TILE_4` and then linear rows. A
`tiling` value has the layout family in its high 16 bits (`GPU_IMAGE_FAMILY_*`)
and the layout in the low 16; `GPU_IMAGE_LINEAR` (1) is common to every device.
`GPU_IMAGE_INTEL_TILE_Y` is Intel's legacy Y tiles (128 bytes by 32 rows, stride
a multiple of 128, offset of 4 KiB); an NV12 picture in it keeps the linear
NV12's `layout_parameter` (CbCr offset, colour space, range) with the CbCr half on
a row of tiles. `GPU_IMAGE_INTEL_TILE_4` is the Tile4 of Intel's Xe-HPG and later
GPUs: the same tile size, stride, offset and parameter rules, with the bytes in
a tile in the order the header's formula gives. The xe driver names Tile4 for
32-bit RGB images it shares and its display scans out; its renderer draws and
samples colour images in linear rows only, so its answer to a question that names
drawing or sampling is linear rows alone. It records an export's description with
the allocation, refuses a later export with another, and its display lays a
presented blob out as recorded. For NV12 it offers Tile4 first, with the CbCr
offset of the decoder's picture of that extent in `layout_parameter`, then
linear rows, each for sampled and shared use and neither for scanout (its
display has no NV12 plane); an NV12 export with tiling 0 is described by the
picture its Vulkan executor bound to the allocation, as for i915 (below). The export checks an NV12 picture's parameter and shape in every
layout, bounds a linear one by its rows and any other by the bytes the device's
layout says it takes. A display commit hands the backend the descriptor each
imported image carried; a plane of a layout other than linear rows must name its
descriptor's stride and offset. The i915 driver exports Intel's layout for an
optimal NV12 picture (below); the xe driver exports Tile4 for an optimal one.
Which display generations take an image is still the answer of
`GPU_DISPLAY_CONSTRAINTS`.

## Mapping into a process

A program receives a token and maps it; it is never given an address.
`GPU_RESOURCE_MAP` (open R, cap `MAPPING`) asks the driver for a view of the
object (the first time only) and returns a session-local `offset` and a `bytes`
length (a whole number of pages, at least the object's size). The offset is
not a physical address and means nothing outside this open. A repeated call
returns the same pair. The program then calls `mmap(2)` on the same descriptor:

```c
struct gpu_resource_map map = { .version = GPU_ABI_VERSION, .size = sizeof(map), .handle = handle };
ioctl(fd, GPU_RESOURCE_MAP, &map);
void *p = mmap(NULL, map.bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)map.offset);
```

Rules for the `mmap`:

- It must be `MAP_SHARED` and must not ask for `PROT_EXEC`. The open must be
  readable, and the protection, now and after any `mprotect`, never exceeds the
  open's access mode (`PROT_WRITE` needs a writable open). Violations are
  `EACCES`.
- `offset` is a page-aligned token of this open; the pages must lie inside one
  object's view. A range may start inside a view and cover only part of it, and
  an object may be mapped more than once; a range that leaves or spans views is
  `EINVAL`. `EOVERFLOW` when the object already has the largest number of
  mappings.
- Cache attributes come from the driver's view, not from the program: cached
  RAM, non-cacheable RAM or device memory (write-combining when the driver asks).
  The PowerVR and Mali renderers map blobs non-cacheable, so a program should
  not expect fast reads from such memory; `GPU_BLOB_HOST` is the way to ask for
  cached memory.
- A mapping holds the object: `GPU_RESOURCE_DESTROY` fails with `EBUSY` until it
  is removed with `munmap`, and closing the descriptor does not remove it.
- A mapping stays with the process that made it. A child created by `fork` does
  not inherit it (the range is empty and faults); the descriptor is inherited and
  the child can map again. So a parent that forks can still destroy its objects.

## Sharing

An open can hand an allocation to another open (same process or another, same
node or another GPU node) by exporting it as a file descriptor the other open
imports. Two forms exist and do not mix: the kernel keeps one kind of
description in each descriptor and refuses to import it with the other form's
request.

| Form | Requests | Capability | Description carried |
| --- | --- | --- | --- |
| Resource | `GPU_RESOURCE_EXPORT`, `GPU_RESOURCE_IMPORT` | `SHARE` | A linear (or driver-named) image: size, format, stride, offset. Used to show an allocation on a display. |
| Allocation | `GPU_ALLOCATION_EXPORT`, `GPU_ALLOCATION_IMPORT` | `ALLOCATION_SHARE` | An application-defined `schema` and up to `GPU_ALLOCATION_METADATA_MAX` (128) bytes of metadata, interpreted only by the communicating libraries. No image; cannot be scanned out. |

A node without the needed capability answers `EOPNOTSUPP` before it reads the
argument, so a program tests the capability bits rather than trying.

**What the descriptor is.** An export creates a kernel object holding one
reference on the allocation's storage and one on the exporting device, and
installs a descriptor in the calling process. It is a capability for the whole
allocation: the image fields or metadata are information for the importer, not a
security boundary, and metadata never proves the memory can be scanned out. The
descriptor is independent of the exporting open; destroying the source resource
or closing the open does not revoke it. An import creates a new resource in the
importing open (new handle, same storage, counted against that open's limits).
The same descriptor can be imported any number of times. A live descriptor
keeps the exporting device from being reset or removed; after the device is
withdrawn, exports and imports on it fail with `ENODEV`. A descriptor of the
allocation form can also be given to a kernel driver that reads the allocation's
pages (the camera driver does this for its buffers, see [Camera](camera.md)).

**Export flags.** `GPU_HANDLE_CLOEXEC` (1) closes the descriptor on exec;
`GPU_HANDLE_CLOFORK` (2) keeps it out of a forked child. Other bits are
`EINVAL`.

**Publication order.** The kernel validates, asks the driver to export, reserves
the lowest free descriptor number, copies the complete output (including `fd` and
the kernel-assigned `device_id`), and only then installs the descriptor. A
failed export leaves nothing behind. `fd` is -1 on input. On import the caller's
`fd` is only read; the caller keeps it and may close it at once.

**Immutable description.** The exporter supplies the description and the kernel
checks it against the resource; `device_id` must be zero and the kernel assigns
the exporting node's identity. An import takes no description: the description
field must be all zero on input and the kernel returns the stored one. Only a
blob can be exported; a storage resource or a scanout import cannot.

**`GPU_RESOURCE_EXPORT`** (open W, cap `SHARE`). The image describes one picture
inside the blob: `width` by `height` in `format` (`GPU_PIXEL_BGRA8888` or
`GPU_PIXEL_RGBA8888`), `stride` at least `4 * width` and a multiple of 4,
`offset` at most 32 bits and inside the blob, `allocation_bytes` equal to the
blob's size, `memory_type` below 32, `usage` a nonzero mask of the eight Vulkan
1.0 image-usage bits. `tiling` is `GPU_IMAGE_LINEAR` with `layout_parameter` 0,
or a layout the device names (see `GPU_IMAGE_LAYOUTS`; a device that names none
answers `EOPNOTSUPP` for anything but linear), in which case the device says how
many bytes the image takes and the image must fit. Linear rows must fit
(`offset + stride * height` within the blob). An NV12 picture (`GPU_PIXEL_NV12`)
may be exported with `tiling` 0: the device then names the layout of the picture
its renderer bound to the blob's allocation and fills in `tiling`, `stride`,
`offset` and the CbCr offset of `layout_parameter` (the colour space and range
stay the exporter's), and the reply carries that description. libvulkan exports
a dedicated NV12 allocation so, as an optimal picture's plane layouts promise
nothing about its rows. A device that names no layouts takes the given stride
and offsets as linear rows; one that names layouts but cannot say refuses
(`EOPNOTSUPP`, or `ENOENT` when no picture is bound, `EINVAL` when the bound one is
not the picture described). On i915 an optimal picture is
`GPU_IMAGE_INTEL_TILE_Y`, a linear one linear rows; on xe an optimal picture is
`GPU_IMAGE_INTEL_TILE_4` (its CbCr half starts on a tile-row boundary after the Y
half), a linear one linear rows. xe answers `ENOENT` when no NV12 picture is
bound to the blob's allocation and `EINVAL` when two or more are.

**`GPU_RESOURCE_IMPORT`** (open W). Needs `SHARE` or a display driver with an
import operation. Inputs: `fd` and `flags`; everything else, including the
`image`, is zero. `flags` zero: the descriptor must come from the same node
(`EXDEV` otherwise); the driver makes an alias of the allocation, returning a
`handle`, a nonzero `resource_id` a command stream of this open can use, and the
stored image. A descriptor of the allocation form, or one that is not a GPU
capability, is `EINVAL`.

**`GPU_IMPORT_SCANOUT`** (1) makes the import a display import. From the same
node it is an ordinary import in which the driver is asked for a resource its
own display can scan out (`ENOTSUP` if it cannot; the program then copies). From
another node it is the checked native import: the destination needs
`GPU_CAP_DISPLAY` and an import operation, the descriptor must be of the
resource form, and the source node must be able to describe the memory as
physical pages (`ENOTSUP` if not; `EIO` if the page description is incomplete or
shorter than the image). The display driver examines this exact allocation
(address reach, alignment, cache behaviour, format) and refuses it with its own
error if it cannot scan it out. Success returns `resource_id` 0: the resource
is a native display import, usable for `GPU_DISPLAY_PRESENT` in blob mode and
for display planes, with no identity in a renderer's command stream. The kernel
keeps the exported capability referenced while the resource exists.
Constraints to allocate against come from `GPU_DISPLAY_CONSTRAINTS`.

**`GPU_ALLOCATION_EXPORT`** (open W, cap `ALLOCATION_SHARE`). `allocation_bytes`
equals the blob's size, `device_id` zero, `schema` nonzero, `metadata_bytes` at
most 128, unused metadata bytes zero. Stored unchanged.

**`GPU_ALLOCATION_IMPORT`** (open W, cap `ALLOCATION_SHARE`). Only `version`,
`size` and `fd` are inputs. The descriptor must come from the same node (the
allocation form never crosses nodes, `EXDEV`) and be of the allocation form. On
success `handle`, a nonzero `resource_id`, and the sender's stored description
(`schema`, `metadata`) are returned for the importer to interpret or refuse.

**Cross-device identity.** Every node has a `device_id` (see
[the interface](gpu-interface.md)); two nodes of one physical GPU, such as a
render node and a display node, are separate nodes. An import on a different
node than the export fails with `EXDEV`, except the scanout import above.
`companion_id` is a hint for choosing a pair and is not consulted on import;
`GPU_SCANOUT_FOREIGN`, a route bit of `GPU_DISPLAY_CONSTRAINTS`, says a display
may take backing from another device but does not promise an arbitrary
allocation imports.

## Errors

In addition to the shared errors in [the interface](gpu-interface.md):

| Error | Cases |
| --- | --- |
| `EINVAL` | Bad structure, flag or range; handle zero, unknown or foreign; `bytes` zero or above `max_resource_bytes` or `GPU_COPY_MAX`; foreign or wrong-form descriptor; image or allocation description out of range. |
| `ENOSPC` | The open already holds `max_resources` objects. |
| `EBUSY` | `GPU_RESOURCE_DESTROY` of a mapped object. |
| `EXDEV` | A descriptor from another node, where not accepted. |
| `EOVERFLOW` | The handle counter, the mapping count or the device's live-export count is exhausted; a view cannot be addressed by the system. |
| `EMFILE`, `ESRCH` | No free descriptor, or no descriptor table, for an export. |
| `ENOTSUP` | A placement condition or scanout import the driver cannot establish; a view a driver cannot provide. |
| `EIO` | The driver's reply broke the request's contract (success without an object, a view that does not cover the object or is not whole pages). |

Drivers return their own errors for memory they cannot offer (for example
`EOPNOTSUPP` for a read of memory the CPU cannot reach, `ENOTSUP` for a map of
an unmappable blob). The Venus driver refuses an image export smaller than 16 or
larger than 4096 pixels on a side.

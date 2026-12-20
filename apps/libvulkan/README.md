# libvulkan-compat

libvulkan-compat is the `libvulkan.so.1` that the Keiland desktop installs on Linux and
FreeBSD (under `/opt/keiland/lib`).  Keiland's programs and compositor load it as their
Vulkan library.  It is a wrapper: the window system and the display are its own, and the
drawing is done by the system's Vulkan, which it loads as a "backend".  It is built for
Linux and FreeBSD only.  zedBSD itself uses `userland/desktop/libvulkan/`, and does not
build this library.

## Why it exists

Keiland is meant to run on embedded and mobile machines as well as on desktops.  On those
machines the Vulkan driver often comes from the vendor of the GPU (Mali, PowerVR, Adreno
and the like), not from Mesa.  Such a vendor `libvulkan` can usually draw, but it often:

- has no Wayland WSI (`VK_KHR_wayland_surface`), or expects another version of libwayland
  than the one Keiland ships;
- has no `VK_KHR_display`, so a compositor cannot drive the screen with it.

So that Keiland does not depend on what each vendor's driver happens to provide, this
library puts its own WSI and display in front of the backend and asks the backend only
to draw:

- **Its own WSI.**  Programs get `VK_KHR_wayland_surface` and `VK_KHR_swapchain` from
  this library.  Their images are passed to the compositor as dma-buf
  (`zwp_linux_dmabuf_v1`), with implicit fences through the dma-buf's sync_file.  The
  backend's own WSI is never used.
- **Its own `VK_KHR_display`.**  The display is driven through the kernel's KMS (DRM
  ioctls, without libdrm).  The compositor gets the DRM device from its seat and hands it
  over with `VK_EXT_acquire_drm_display`.
- **Any backend that can draw.**  The backend is opened with `dlopen` and called through
  function pointers.  It can be the Khronos loader with Mesa's drivers, a vendor's
  single-file `libvulkan`, or a software driver such as lavapipe.  The first display path
  copies the backend's image to a KMS dumb buffer, so it works with a backend that has
  nothing to do with DRM (lavapipe included).

## Notes for whoever changes it

- The symbols keep the standard Vulkan names.  The backend is opened with `RTLD_DEEPBIND`
  where the C library has it, so that the backend's own calls do not come back into this
  library.  Set `KEILAND_VULKAN_NO_DEEPBIND=1` to turn that off.  The library is linked
  with `-Wl,-Bsymbolic`.
- The backend is looked for at `KEILAND_VULKAN_BACKEND` when set, then at the path in
  `<sysconfdir>/vulkan-backend`, then at the built-in list of system paths.
- The code of zedBSD's own `libvulkan` is not shared with it: that one is a driver, and
  its WSI is tied to zedBSD's kernel handles.
- `linux/` and `freebsd/` hold the fence (sync_file) code of each system.

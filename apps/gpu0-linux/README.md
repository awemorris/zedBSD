# gpu0-linux

`apps/gpu0-linux` builds zedBSD's native Vulkan library
(`userland/desktop/libvulkan`), Wayland client library
(`userland/desktop/libwayland`), and Vulkan test programs (`mview`,
`vkquad`, and `vkcompute`) as static Linux binaries that talk directly
to `/dev/gpuN` character devices without shared libraries.

## Difference from `apps/libvulkan`

`apps/libvulkan` builds a shared-library wrapper (`libvulkan.so.1`) that
implements Wayland WSI and KMS display output on top of another Vulkan
driver loaded at runtime with `dlopen` (such as a system Vulkan loader
or vendor ICD).

`apps/gpu0-linux` does not wrap another Vulkan driver.  It compiles
zedBSD's own `libvulkan` as a static archive (`libvulkan.a`) that opens
`/dev/gpuN` directly and issues the GPU UAPI ioctls defined under
`include/uapi/gpu*.h`.  Because the host C library is Linux, the UAPI
headers use Linux `errno` and ioctl number encodings
(`KERN_UAPI_HOST_LIBC`), matching a Linux kernel driver compiled against
the same UAPI.

## Building

Run `make` from the repository root:

```sh
make -j4 -f apps/gpu0-linux/Makefile
```

Variables that can be overridden on the command line:

- `GPU0_LINUX_CC`: C compiler (default: `gcc`)
- `GPU0_LINUX_AR`: archiver (default: `ar`)
- `GPU0_LINUX_BUILD`: build output directory (default: `build/gpu0-linux`)
- `PREFIX`: install prefix baked into `KEILAND_DATADIR` (default: `/usr`)
- `DESTDIR`: staging root used by `install` (default: empty)

Example cross-build with a static cross-compiler and target archiver:

```sh
make -j4 -f apps/gpu0-linux/Makefile \
    GPU0_LINUX_CC=<cross-cc> \
    GPU0_LINUX_AR=<cross-ar> \
    GPU0_LINUX_BUILD=build/gpu0-linux-cross
```

Build outputs placed under `$(GPU0_LINUX_BUILD)`:

- `lib/libvulkan.a`
- `lib/libwayland-client.a`
- `bin/mview`
- `bin/vkquad`
- `bin/vkcompute`
- `share/mview/qs40/` (`model.txt`, `rig.txt` and `tex/*.pam`)
- `share/mview/qs40-lite/` (`model.txt`, `rig.txt` and `tex/*.pam`)

To install into a target root filesystem:

```sh
make -f apps/gpu0-linux/Makefile install DESTDIR=<rootfs> PREFIX=/usr
```

## Programs

All three programs are linked statically (`-static`) and do not require
a dynamic linker or Khronos Vulkan loader:

- `vkquad [--device-index=N]`
  Draws an offscreen textured quad through Vulkan 1.0, reads back the
  pixels, and prints a single status line (`VKQUAD ok ...` or
  `VKQUAD fail ...`).

- `vkcompute [-a] [-s N] [-t NAME] [-l] [-n] [-g ...]`
  With no arguments, runs a single compute dispatch over a storage
  buffer and checks the output words.  With `-a`, `-s N`, or `-t NAME`,
  runs the staged compute oracle checks; `-l` lists available shader
  checks.

- `mview --direct [--frames=N] [--spin=SECONDS] [--model=DIR]`
  Renders a 3D model directly to a display through `VK_KHR_display`
  without a Wayland compositor.  When `--model` is omitted, it loads
  `$(PREFIX)/share/mview/qs40`.

When no `/dev/gpuN` device is present, each program exits with status 1
after reporting that `vkEnumeratePhysicalDevices` found no device.

## Kernel requirements

Running against hardware requires a Linux kernel driver that:

- provides `/dev/gpuN` character device nodes accessible for read-write
  `open()` by the calling process;
- implements the zedBSD GPU UAPI ioctl interface (`include/uapi/gpu*.h`)
  using Linux `errno` values and Linux `_IO*` ioctl numbers; and
- exposes direct-display scanout support on `/dev/gpuN` when using
  `mview --direct`.

No DRM/KMS driver, `libdrm`, or shared C library is required for static
`/dev/gpuN` execution.

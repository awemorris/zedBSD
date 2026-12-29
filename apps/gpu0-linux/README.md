# gpu0-linux

`apps/gpu0-linux` builds zedBSD's native graphics libraries and test
programs for Linux talking directly to `/dev/gpuN` character devices.
Two build modes are provided:

- **Static (`all`, `install`)**: builds `libvulkan.a`,
  `libwayland-client.a`, and statically linked `mview`, `vkquad`, and
  `vkcompute` that require no shared libraries or dynamic loader.
- **Shared (`shared`, `install-shared`)**: builds six shared libraries
  (`libwayland-client.so.0`, `libwayland-egl.so.1`, `libvulkan.so.1`,
  `libEGL.so.1`, `libGLESv2.so.2`, `libGL.so.1`), their unversioned
  `.so` links, and dynamically linked `egltest`, `glescompute`, `mview`,
  `vkquad`, and `vkcompute`.

## Difference from `apps/libvulkan`

`apps/libvulkan` builds a shared-library wrapper (`libvulkan.so.1`) that
implements Wayland WSI and KMS display output on top of another Vulkan
driver loaded at runtime with `dlopen` (such as a system Vulkan loader
or vendor ICD).

`apps/gpu0-linux` does not wrap another Vulkan driver.  It compiles
zedBSD's own `libvulkan` (plus `libwayland-client`, `libwayland-egl`,
`libEGL`, `libGLESv2`, and `libGL` in the shared build) directly on top
of `/dev/gpuN` using the GPU UAPI ioctls defined under
`include/uapi/gpu*.h`.  Because the host C library is Linux, the UAPI
headers use Linux `errno` and ioctl number encodings
(`KERN_UAPI_HOST_LIBC`), matching a Linux kernel driver compiled against
the same UAPI.

## Building

Run `make` from the repository root.

Static build (default goal `all`):

```sh
make -j4 -f apps/gpu0-linux/Makefile
```

Shared build (`shared`):

```sh
make -j4 -f apps/gpu0-linux/Makefile shared
```

Variables that can be overridden on the command line:

- `GPU0_LINUX_CC`: C compiler (default: `gcc`)
- `GPU0_LINUX_AR`: archiver used by the static build (default: `ar`)
- `GPU0_LINUX_BUILD`: build output directory (default: `build/gpu0-linux`)
- `GPU0_LINUX_INSTALL_MVIEW_DATA`: set to `y` to include `share/mview/`
  when running `install-shared` (default: `n`, because Keiland installs
  the same model data)
- `PREFIX`: install prefix baked into `KEILAND_DATADIR` (default: `/usr`)
- `DESTDIR`: staging root used by `install` and `install-shared`
  (default: empty)

Example cross-build with a static cross-compiler and target archiver:

```sh
make -j4 -f apps/gpu0-linux/Makefile \
    GPU0_LINUX_CC=<cross-cc> \
    GPU0_LINUX_AR=<cross-ar> \
    GPU0_LINUX_BUILD=build/gpu0-linux-cross
```

Example cross-build of the shared libraries and dynamic programs:

```sh
make -j4 -f apps/gpu0-linux/Makefile \
    GPU0_LINUX_CC=<cross-cc-shared> \
    GPU0_LINUX_BUILD=build/gpu0-linux-shared \
    shared
```

All programs (both static and dynamic) are linked with
`-Wl,-z,stack-size=0x100000` (1 MiB `PT_GNU_STACK`) to match zedBSD's
default thread stack size under musl, whose default thread stack is
128 KiB.  glibc ignores this segment size.

## Outputs and installation

Static build outputs under `$(GPU0_LINUX_BUILD)`:

- `lib/libvulkan.a`
- `lib/libwayland-client.a`
- `bin/mview`
- `bin/vkquad`
- `bin/vkcompute`
- `share/mview/aurora/` (`model.txt`, `rig.txt` and `tex/*.pam`)
- `share/mview/qs40/` (`model.txt`, `rig.txt` and `tex/*.pam`)
- `share/mview/qs40-lite/` (`model.txt`, `rig.txt` and `tex/*.pam`)

Shared build outputs under `$(GPU0_LINUX_BUILD)`:

- `lib/libwayland-client.so.0` and `lib/libwayland-client.so`
- `lib/libwayland-egl.so.1` and `lib/libwayland-egl.so`
- `lib/libvulkan.so.1` and `lib/libvulkan.so`
- `lib/libEGL.so.1` and `lib/libEGL.so`
- `lib/libGLESv2.so.2` and `lib/libGLESv2.so`
- `lib/libGL.so.1` and `lib/libGL.so`
- `bin-shared/egltest`
- `bin-shared/glescompute`
- `bin-shared/mview`
- `bin-shared/vkquad`
- `bin-shared/vkcompute`

Shared libraries are linked without `RUNPATH` so they install directly
into `$(PREFIX)/lib` (such as `/usr/lib` on a target image).  For local
runs out of `$(GPU0_LINUX_BUILD)`, set
`LD_LIBRARY_PATH=$(GPU0_LINUX_BUILD)/lib`.  The unversioned
`libGLESv2.so` symbolic link is required at runtime because `libEGL`
opens `libGLESv2.so` with `dlopen()` inside `eglGetProcAddress()`.

To install into a target root filesystem, use **either** `install`
(static) **or** `install-shared` (dynamic), not both into the same
`DESTDIR`/`PREFIX`: both targets install `mview`, `vkquad`, and
`vkcompute` under `$(DESTDIR)$(PREFIX)/bin/` and will overwrite each
other.

Static installation:

```sh
make -f apps/gpu0-linux/Makefile install DESTDIR=<rootfs> PREFIX=/usr
```

Shared installation (omits `share/mview/` by default; add
`GPU0_LINUX_INSTALL_MVIEW_DATA=y` when installing without Keiland):

```sh
make -f apps/gpu0-linux/Makefile install-shared DESTDIR=<rootfs> PREFIX=/usr
```

## Programs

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
  `$(PREFIX)/share/mview/aurora` and cycles through all eight clips; pass
  `--model=$(PREFIX)/share/mview/qs40` for QS-40.

- `egltest [--display=NAME] [--platform=wayland|display|pbuffer] [--size=WxH] [--frames=N] [--scene=...]`
  Shared build only.  Exercises EGL and OpenGL ES 2.0/3.0 rendering on
  a Wayland window, direct display, or offscreen pbuffer.  Run
  `egltest --help` to print usage.

- `glescompute [--platform=auto|surfaceless|default] [--repeat=N] [--no-indirect]`
  Shared build only.  Runs OpenGL ES 3.1 compute shaders over shader
  storage buffers in a pbuffer context and checks the results against
  CPU calculations.

When no `/dev/gpuN` device is present, the Vulkan programs exit with
status 1 after reporting that `vkEnumeratePhysicalDevices` found no
device, and `glescompute` exits with status 1 after reporting
`GLESCOMPUTE FAIL eglInitialize (0x3001)`.

## Kernel requirements

Running against hardware requires a Linux kernel driver that:

- provides `/dev/gpuN` character device nodes accessible for read-write
  `open()` by the calling process;
- implements the zedBSD GPU UAPI ioctl interface (`include/uapi/gpu*.h`)
  using Linux `errno` values and Linux `_IO*` ioctl numbers; and
- exposes direct-display scanout support on `/dev/gpuN` when using
  `mview --direct` or `egltest --platform=display`.

No DRM/KMS driver or `libdrm` is required.  The static build also needs
no shared C library or dynamic loader; the shared build requires the
target dynamic loader and `libc.so` in the root filesystem.

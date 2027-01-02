# browser-linux

## What this is

A build of libkeiland and the Browser App that runs on a plain Wayland
compositor of Linux, so that the browser can be tried on a development machine.
The Makefile's build (below, "Building") is a tool for testing and development:
it has no install step and no package, and the host's compiler builds
everything into one directory.  To install the browser as Mikuscape, use the
CMake build ("Installing").

## Requirements

- gcc or clang, and GNU make.
- The Vulkan headers (`libvulkan-dev` on Debian).  Only the headers are needed
  to build; at run time the Vulkan layer of the build opens the host's
  `libvulkan.so.1` with `dlopen`.
- A Wayland compositor to run the program on (weston, for example).  It needs
  `xdg-shell`; it does not need to be Keiland's own.
- Sound is optional.  `libasound2` (alsa-lib) is opened at run time; the
  `pulse` route needs the `pulse` PCM of alsa-plugins.

## Building

From the repository root:

    make -f apps/browser/linux/Makefile -j8

Variables:

- `MIKUSCAPE_LINUX_BUILD`: the output directory (default `build/browser-linux`).
- `MIKUSCAPE_LINUX_OPT`: the optimisation flags (default `-O2 -g`).
- `MIKUSCAPE_LINUX_SANITIZE`: a sanitizer for the whole build, for example
  `address` or `address,undefined`.  With clang the sanitizer's runtime is a
  shared library, so it must be found at run time (for example through
  `LD_LIBRARY_PATH`).
- `CC`: the compiler (`CC=clang`).

Targets:

- `all`: `keiland` and `browser` (the default).
- `keiland`: `lib/libkeiland.so`, `bin/kuidemo` and the fonts.
- `browser`: `lib/libbrowser.so`, `bin/browser`, `share/browser/*.html` and the
  fonts.
- `clean`: removes the output directory.
- `print-keiland-excluded`, `print-browser-excluded`: the files of the
  libraries that this build leaves out, one a line.

The program embeds the absolute path of the output directory for its libraries,
fonts and pages, so the directory must not be moved after the build.

## Installing

The CMake build (`CMakeLists.txt` of this directory) builds the same sources
into Mikuscape and installs it.  It needs CMake 3.20 or later, GNU make (which
prints the source lists for it), a C compiler and the Vulkan headers
(`libvulkan-dev` on Debian).  It downloads nothing.  From the repository root:

    cmake -S apps/browser/linux -B <build> -DCMAKE_INSTALL_PREFIX=<prefix>
    cmake --build <build> -j4
    cmake --install <build>
    <prefix>/bin/mikuscape https://example.com/

Options of the configure step:

| option | meaning |
| --- | --- |
| `-DCMAKE_INSTALL_PREFIX=<dir>` | where it is installed (default `/usr/local`) |
| `-DCMAKE_BUILD_TYPE=<type>` | `RelWithDebInfo` (default, `-O2 -g`) or `Release` (`-O2`) |
| `-DMIKUSCAPE_VULKAN_INCLUDE=<dir>` | the directory holding `vulkan/vulkan_core.h` (default: the system's headers) |
| `-DMIKUSCAPE_COMMIT=<commit>` | the commit About shows (default: git's, or `unknown`) |
| `-DMIKUSCAPE_WERROR=OFF` | do not make warnings errors (default `ON`) |

The prefix is chosen when the build is configured: the paths of the libraries,
the fonts and the pages are compiled into the program.  The installed tree
cannot be moved, and `cmake --install --prefix <another directory>` stops
without installing anything; configure again instead.  `DESTDIR` works, for
building a package.

It installs `bin/mikuscape`, `bin/mikuscape-video-check` (see "Video"), the
libraries in `<libdir>/mikuscape`, the PDF
helper in `libexec/mikuscape` and the fonts, licenses and pages in
`share/mikuscape`.  For the desktop it installs the entry in
`share/applications`, the metainfo in `share/metainfo` and the icons in
`share/icons/hicolor`.  The entry starts `mikuscape` by name, so a desktop
finds it when `<prefix>/bin` is on its `PATH`.

A distribution without `/etc/ssl/cert.pem` (Debian is one) needs
`--ca-file=/etc/ssl/certs/ca-certificates.crt` to open an `https` page.

## Flatpak

`flatpak/io.noctvm.mikuscape.yml` builds Mikuscape with the CMake build, on the
`org.freedesktop.Platform` and `org.freedesktop.Sdk` runtimes, version 25.08:

    cd apps/browser/linux/flatpak
    flatpak-builder --user --install --force-clean build-dir io.noctvm.mikuscape.yml
    flatpak run io.noctvm.mikuscape

What the sandbox is allowed to use (`finish-args`), and why:

- `--socket=wayland`: Mikuscape is a Wayland program.
- `--device=dri`: it draws and decodes video with Vulkan.
- `--socket=pulseaudio`: it plays sound.
- `--share=network`: it loads pages.
- `--filesystem=xdg-download`: downloads go to the host's download folder.
- `--persist=.config/keiland`: the settings kept under the home directory stay
  with the application's own data.

The only folder of the host the sandbox sees is the download folder, so the
window that chooses a file shows no other file of the host.

## Video

The installed program `mikuscape-video-check` tells whether the GPU decodes the
browser's H.264 video on this machine.  In the Flatpak:

    flatpak run --command=mikuscape-video-check io.noctvm.mikuscape

Outside it, run `<prefix>/bin/mikuscape-video-check`.  Running both on one
machine shows whether the sandbox makes a difference.

The browser decodes with the GPU through Vulkan Video only (not VA-API), and
otherwise with the processor.  The processor decodes H.264 only: H.265 and VP9
play with a GPU or not at all.  Outside zedBSD the browser does not offer VP9
to pages unless it runs with `BROWSER_VP9=1`.

What the check prints, and how to read it:

- `Sandbox:` and `GL:`: the Flatpak's runtime and its GL extensions, which
  carry the Vulkan drivers there.
- `Devices:`: the render nodes, and whether they can be opened.
- `GPU`: each device Vulkan sees, with its driver and the extensions video
  decoding is made of.  `(software)` is a renderer on the processor.
- `What the browser would use:`: the answer of the same library the browser
  asks.  It is the one to go by when it differs from the extensions above.
- `why:`: what that library logged, when the GPU does not decode H.264.
- `Try:`: for an Intel or AMD GPU that offers no H.264 decode, the same check
  with the variable of Mesa's driver that turns video decoding on
  (`ANV_DEBUG=video-decode` or `RADV_EXPERIMENTAL=video_decode`).  Outside a
  Flatpak the line expects `mikuscape-video-check` on the `PATH`.
- `Result:`: the last line, one of three answers.

It exits with 0 when the GPU decodes H.264, 1 when the processor does and 2 for
a wrong argument.  `--verbose` adds libmedia's whole log and every extension of
each GPU.  It writes no file, uses no network and prints no name of the machine
or its user, so the screen can be pasted into a report.

## Running

    WAYLAND_DISPLAY=<socket> KEILAND_AUDIO=null build/browser-linux/bin/browser \
        [--no-gpu] [--width=N] [--height=N] \
        [--ca-file=/etc/ssl/certs/ca-certificates.crt] URL

`--no-gpu` makes the browser draw its window with the CPU.  Without it the
browser draws with Vulkan, and if Vulkan cannot show the window it says so on the
standard error and falls back to the CPU.
`KEILAND_APPEARANCE` (`light` or `dark`) and `KEILAND_ACCENT` (`blue`,
`purple`, `pink`, `red`, `orange`, `yellow`, `green` or `graphite`) set the
colours of the interface; they are read once, at the first use.

The browser's default trusted roots come from `/etc/ssl/cert.pem` only, and
Debian has no such file, so give the bundle of the host with `--ca-file` to
open an `https` page.

## Sound

`KEILAND_AUDIO` chooses where the sound of a process goes:

- `auto` (the default when it is unset or empty): tries `pulse`, then `alsa`,
  then `null`.  A candidate that fails or does not answer is skipped, and the
  choice is made within about two seconds.
- `pulse`: the `pulse` PCM of alsa-lib.
- `alsa`: the `default` PCM of alsa-lib.
- `null`: nothing is played; the stream runs against a clock.
- `wav:<absolute directory>`: each stream is written to a WAV file
  `<directory>/stream-<pid>-<n>.wav`.  The directory must exist.

The choice, and the reason a candidate was skipped, is printed once to stderr
as a line that starts with `keiland: sound:`.  An unknown value plays to `null`
and says so.  An explicit `pulse` or `alsa` that cannot be opened does not
fall back and does not abort the program: the stream reports an error and the
sound is not played.

Notes:

- When the ring of a stream runs dry (the application is late), silence is
  written to the device and the clock goes on.  A WAV file gets the silent
  frames as well, so a test that compares a waveform should fill the ring
  before it starts the stream.
- The device is written by a thread of the library (the pump), never by the
  thread of the application.  The thread is not joined when the process exits,
  so the last few milliseconds may be missing from a file.  The header of a WAV
  file is rewritten after every write, so the file is always valid.

## Display

The Vulkan layer of the build (`libvulkan.so.1` in the output directory, which
loads the host's Vulkan) can show a frame to the compositor in two ways:

- By DMA-BUF: the frame stays in GPU memory and the compositor reads it through
  `zwp_linux_dmabuf_v1`.
- By `wl_shm`: the frame is read back and copied into a shared-memory buffer.
  It is slower, and it works with any compositor.

It uses `wl_shm` by itself when the Vulkan device is a CPU device (a software
renderer such as lavapipe) or when the compositor has no `zwp_linux_dmabuf_v1`
(weston on an X11 backend has none), and DMA-BUF otherwise.  A compositor with
neither leaves the browser to draw on the CPU.  To choose by hand, for a test,
set `LIBVULKAN_COMPAT_WSI=shm` or `LIBVULKAN_COMPAT_WSI=dmabuf`; any other value
is ignored.

## Limits

Keiland's own extensions do not exist on a plain compositor, so what they carry
is not there: application menus, glass, the keyboard inset and the system
settings answer that they are not supported, and so does every device service
(Bluetooth, Wi-Fi, telephony, notifications, the system's volume and mute).
The title bar, with back, forward, reload and the address box, is drawn by the
library where the compositor frames no window, and shows no tabs.  The list of
what is stubbed and what works is in
[apps/libkeiland/README.md](../../libkeiland/README.md).

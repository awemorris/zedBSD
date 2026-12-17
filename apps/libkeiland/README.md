# libkeiland platform layers

libkeiland is the small GUI library that zedBSD's desktop programs and the mikuterm
terminal draw with.  Most of it is portable C and lives in `userland/desktop/libkeiland/`
(the widgets in `ui/`, the platform-neutral code, and zedBSD's own backend).  This
directory holds the layers that sit outside zedBSD and let other programs use the same
library on another operating system.

- `win32/`: the Windows backend.  It implements the window, input, IME, clipboard,
  drag and drop, title bar and presentation on the Win32 API, and the stubs
  (`unsupported.c`) of what Windows does not have.  It is used by
  `apps/terminal-win32` (mikuterm for Windows) and `apps/browser-win32`.
- `android/`: the Android backend.  It runs a libkeiland program as a
  NativeActivity: the Activity's callbacks and the input queue become libkeiland's
  events (`activity.c`, `app.c`, `input.c`), the one native window is shown as
  logical windows drawn on the processor (`window.c`, `present.c`), and the title bar
  with its tabs is a strip libkeiland draws itself (`titlebar.c`, `tabs.c`).  What only
  Java can reach (the soft keyboard and input methods, the clipboard, menus, the
  system's light or dark mode and accent, the insets) comes through a bridge
  (`bridge.c`, `bridge-jni.c`, and the classes in `java/io/noctvm/keiland/`).  The
  functions it does not have are stubbed in `unsupported.c`.  It is used by
  `apps/terminal-android` and `apps/displaysink-tv-android`.
- `cmake/keiland-sources.cmake`: the lists of source files a CMake build reads, as
  paths from the root of the tree.  `KEILAND_COMMON_SOURCES` are the files every
  system shares; `KEILAND_WIN32_SOURCES` are a Windows program's files (the Windows
  platform layer in `userland/desktop/libkeiland/platform/` and `win32/`);
  `KEILAND_ANDROID_SOURCES` are an Android program's files (`android/`), which a
  program builds with `KEILAND_POSIX_SOURCES`.  `apps/terminal-win32/CMakeLists.txt`,
  `apps/terminal-android/native/CMakeLists.txt` and
  `apps/displaysink-tv-android/native/CMakeLists.txt` include it.

`apps/browser-win32/Makefile` names the same Windows files in its own lists.

## These layers have no Keiland compositor

On zedBSD, and on Keiland's own compositor for Linux and FreeBSD, libkeiland reaches the
system's devices (sound, Bluetooth, Wi-Fi, the phone and so on) through Keiland's Wayland
extensions, and the compositor does the work.  The layers here are the other case: the
program runs on Windows or Android, where there is no such compositor, so the window and
the input come from the system and the devices libkeiland cannot reach are stubs.  A
stubbed function does not fail the build: it returns `ENOTSUP` (or `NULL`, or 0, or does
nothing, by its return type), so a program that uses a device must check the result.  The
sound calls (`kl_audio_*`, `kl_system_audio_*`) are stubs in both layers today.  See
"Where libkeiland runs" in [docs/architecture/keiland.md](../../docs/architecture/keiland.md).

A layer for an ordinary Wayland compositor on Linux (no Keiland extensions) is planned.

# libkeiland platform layers

libkeiland is the small GUI library that zedBSD's desktop programs and the mikuterm
terminal draw with.  Most of it is portable C and lives in `userland/desktop/libkeiland/`
(the widgets in `ui/`, the platform-neutral code, and zedBSD's own backend).  This
directory holds the layers that sit outside zedBSD and let other programs use the same
library on another operating system.

- `win32/`: the Windows backend.  It implements the window, input, IME, clipboard,
  drag and drop, title bar and presentation on the Win32 API, and the stubs
  (`unsupported.c`) of what Windows does not have.  It is used by
  `apps/terminal/win32` (mikuterm for Windows) and `apps/browser/win32`.
- `android/`: the Android backend.  It runs a libkeiland program as a
  NativeActivity: the Activity's callbacks and the input queue become libkeiland's
  events (`activity.c`, `app.c`, `input.c`), the one native window is shown as
  logical windows drawn on the processor (`window.c`, `present.c`), and the title bar
  with its tabs is a strip libkeiland draws itself (`titlebar.c`, `tabs.c`).  What only
  Java can reach (the soft keyboard and input methods, the clipboard, menus, the
  system's light or dark mode and accent, the insets) comes through a bridge
  (`bridge.c`, `bridge-jni.c`, and the classes in `java/io/noctvm/keiland/`).  The
  functions it does not have are stubbed in `unsupported.c`.  It is used by
  `apps/terminal/android` and `apps/displaysink-tv/android`.
- `linux/`: the layer for an ordinary Wayland compositor on Linux (weston, GNOME,
  KDE, Sway and the like).  It is described in the next section.  It is used by
  `apps/browser/linux`.
- `cmake/keiland-sources.cmake`: the lists of source files a CMake build reads, as
  paths from the root of the tree.  `KEILAND_COMMON_SOURCES` are the files every
  system shares; `KEILAND_WIN32_SOURCES` are a Windows program's files (the Windows
  platform layer in `userland/desktop/libkeiland/platform/` and `win32/`);
  `KEILAND_ANDROID_SOURCES` are an Android program's files (`android/`), which a
  program builds with `KEILAND_POSIX_SOURCES`.  `apps/terminal/win32/CMakeLists.txt`,
  `apps/terminal/android/native/CMakeLists.txt` and
  `apps/displaysink-tv/android/native/CMakeLists.txt` include it.

`apps/browser/win32/Makefile` names the same Windows files in its own lists.

## These layers have no Keiland compositor

On zedBSD, and on Keiland's own compositor for Linux and FreeBSD, libkeiland reaches the
system's devices (sound, Bluetooth, Wi-Fi, the phone and so on) through Keiland's Wayland
extensions, and the compositor does the work.  The layers here are the other case: the
program runs on Windows or Android, where there is no such compositor, so the window and
the input come from the system and the devices libkeiland cannot reach are stubs.  A
stubbed function does not fail the build: it returns `ENOTSUP` (or `NULL`, or 0, or does
nothing, by its return type), so a program that uses a device must check the result.  The
system's audio controls (`kl_system_audio_*`) are stubs in all of them, and so are the
playback streams (`kl_audio_*`) on Android.  See
"Where libkeiland runs" in [docs/architecture/keiland.md](../../docs/architecture/keiland.md).

The Linux layer and the Windows layer below have a way to play sound.

## The Linux layer (`linux/`)

`linux/` builds libkeiland as a client of an ordinary Wayland compositor on Linux, one
that has none of Keiland's extensions.  It is a layer for running and testing a libkeiland
program on a development machine, such as the Browser App in `apps/browser/linux`.  It is
not the library that the Keiland compositor's own Linux build uses: that one
(`apps/keiland/linux`) talks to Keiland's compositor through the extensions, as it does on
zedBSD.  Both are described in "Where libkeiland runs" of the architecture document.

### What it is made of

Unlike `win32/` and `android/`, the layer does not replace the window code.  The window,
input and presentation files of `userland/desktop/libkeiland/ui/` are already a client of
the standard protocols, so the layer takes them as they are and adds only what an
ordinary compositor does not give, such as a title bar.  `linux.mk` lists the files, by
name:

- The files every layer shares and the generic Wayland client files of
  `userland/desktop/libkeiland/`.
- `theme.c`: the appearance.  There is no compositor to ask, so the program reads it
  from the environment when the first call needs it: `KEILAND_APPEARANCE` is `light`
  (the default) or `dark`, and `KEILAND_ACCENT` is one of `blue` (the default), `purple`,
  `pink`, `red`, `orange`, `yellow`, `green` and `graphite`.  It is read once; a watch
  of the appearance never calls back.
- `chrome.c`, `chrome-pointer.c`, `chrome-touch.c`, `chrome-edge.c`, `chrome-edit.c`,
  `chrome-field.c`, `edit-text.c`, `titlebar.c` and `titlebar-place.c`: the window's
  title bar (below).
- `audio-local.c`, `audio-sink.c` and `audio-clock.c`: sound (below).
- `unsupported.c`: the stubs, generated.
- Two files of `apps/keiland/linux/backend/`, which the layer compiles as they are: the
  pump that carries a stream's frames to a device (`audio/pump.c`) and the code that
  plays to alsa-lib's PCMs (`audio-stream-linux.c`).

### What works and what does not

What works is what the standard protocols carry:

- Windows (`xdg-shell`, with `zxdg_decoration_manager_v1` when the compositor has it),
  pointer, keyboard and touch input, drawing into `wl_shm` buffers, and drawing with
  Vulkan.
- A title bar, with the controls a program declares (`kl_titlebar_*` in the menu and
  controls modes; below).
- The clipboard, drag and drop, and the primary selection (`wl_data_device_manager`,
  `zwp_primary_selection_device_manager_v1`).
- Text input (`zwp_text_input_v3`) and tablets (`zwp_tablet_manager_v2`).  What the keys
  type (`kl_window_text_mode`) is told only by a Keiland extension, so it answers direct
  here (and on Windows and Android) and the caret stays a bar.
- Sound (below).

The security keys (`kl_security_key_*`) are not stubbed on Linux: libkeiland has the
client of Keiland's `kl_security_key_manager_v1`, so they work on Keiland's compositor,
which talks to the keys.  An ordinary Wayland compositor does not offer the global, and
`kl_security_key_capabilities` answers 0 there, as it does on Android, whose layer stubs
them.  On Windows the system carries them out (below).

Everything that is done by a Keiland extension, or by a device service of the Keiland
compositor, is a stub.  The stub of a function that returns `int` returns `ENOTSUP`, a
function that returns a pointer returns `NULL`, any other value returns 0, and a `void`
function does nothing.  A program must check the result.  The stubbed areas are:

- the title bar's tabs and suggestions (`kl_titlebar_add_tab`, `_remove_tab`,
  `_set_tab`, `_set_tabs_options`, `_set_suggestions`), menus (`kl_menu_*`,
  `kl_window_menu_*`, `kl_context_menu_*`), glass (`kl_glass_*`), the desktop surface
  (`kl_desktop_*`), the keyboard inset (`kl_keyboard_inset_*`) and the edit operations
  (`kl_edit_*`);
- the desktop's settings (`kl_settings_*`);
- every system call (`kl_system_*`): Wi-Fi, Bluetooth, the phone, power, printers,
  notifications, mail and the rest.  That includes the system's audio controls
  (`kl_system_audio_*`: output devices, volume, mute), which belong to the compositor.

`stubs.py` writes `unsupported.c` from the public headers, so that a function the layer
does not define is a stub and not a link error:

    /usr/bin/python3 -I apps/libkeiland/tools/stubs.py --layer=linux          # writes it
    /usr/bin/python3 -I apps/libkeiland/tools/stubs.py --layer=linux --check  # fails when it differs

### The title bar

A compositor that frames no window (GNOME, weston and the like) leaves the title bar
to the program.  The layer draws it, as a sub-surface above the window's surface, and
counts it in the window geometry; the program's surface and drawing stay as they are.

- The bar shows the title, or the controls the program declares (navigation, a box with
  the location and its load, buttons with labels), and at its right end the buttons that
  minimize, maximize and close.  A box pressed is edited in place, with the clipboard
  and the input method.
- A drag on the bare bar moves the window, a second press soon after the first
  maximizes it or gives its size back, and the right button asks for the compositor's
  window menu.
- A finger does the same on the bar: a tap presses a control or edits the box, a second
  tap on the bare bar maximizes, and a drag of more than 10 units moves the window.
  Fingers do not resize.
- A floating window has a soft shadow, fainter when it is not focused.  The pointer
  resizes the window from the 12 logical units outside it, both edges within 16 units
  of a corner, with the matching cursor shape where the compositor offers
  `wp_cursor_shape_manager_v1`.  The shadow is outside the window geometry.  A
  maximized or tiled window has neither.
- The smallest size asked of the compositor keeps a page of 360 x 120 logical units,
  or the window's own smallest size.  It is a hint (`xdg_toplevel.set_min_size`):
  weston's desktop shell lets a drag go below it.
- Where the compositor frames the window (KDE, through `zxdg_decoration_manager_v1`),
  its frame moves and resizes the window; the layer's bar holds the program's controls
  alone, without a shadow, and there is no bar while the program declares none.
- A full-screen window has no bar, and under Keiland's compositor, which draws the
  title bar itself, the layer draws none.

### Building

The Linux layer has no build of its own.  `apps/browser/linux/Makefile` includes
`linux/Makefile.linux`, which makes `lib/libkeiland.so`; `make -f apps/browser/linux/Makefile
keiland` builds it with `bin/kuidemo` (a demonstration program of the widgets) and the fonts.
The build needs the host's compiler, GNU make and the Vulkan headers.  See
`apps/browser/linux/README.md` for the variables, the other targets and how to run
a program.

### Sound

The streams of `kl_audio_*` work.  There is no compositor to hand them to, so the program
plays them itself, from a thread of the library.  The environment variable
`KEILAND_AUDIO`, read once when the first stream opens, says where the sound goes:

| Value | Where |
| --- | --- |
| unset, empty or `auto` | The first of `pulse`, `alsa` and `null` that starts. |
| `pulse` | alsa-lib's `pulse` PCM (alsa-plugins; PipeWire's `pipewire-pulse` serves it too). |
| `alsa` | alsa-lib's `default` PCM. |
| `null` | Nothing is played.  The stream runs at its rate against the clock. |
| `wav:<absolute directory>` | Each stream is written to a new file `stream-<pid>-<n>.wav` in the directory, which must exist. |

alsa-lib is opened at run time, so it is not needed to build.  A value that means nothing
plays to `null`, with one line on the standard error.  The sink in use is printed once, as a
line that starts with `keiland: sound:`.  `pulse` and `alsa` named explicitly do not
fall back: if the device cannot be opened, the stream reports an error and the program
goes on.  The design of the sinks and of the transport under them is in
[the audio architecture](../../docs/architecture/audio.md#63-libkeiland-without-a-keiland-compositor).

## The Windows layer (`win32/`)

`win32/` builds libkeiland as a Windows program's library: the window, the input, the
clipboard and the rest come from the system, and what Windows has no counterpart for
is a stub (`unsupported.c`, written by `tools/stubs.py`).

### Sound

The streams of `kl_audio_*` work.  The program plays them itself, from a thread of the
library per stream, to the default sound device through WASAPI (shared mode, driven by
an event).  The audio engine of Windows converts the format and the rate, so a stream is
opened with the format it asks for.  The environment variable `KEILAND_AUDIO`, read once,
says where the sound goes:

| Value | Where |
| --- | --- |
| unset, empty or `auto` | The default sound device.  Without one the stream runs against a clock, and moves to the device when one comes. |
| `null` | Nothing is played.  The stream runs at its rate against the clock. |
| `wav:<absolute directory>` | Each stream is written to a new file `stream-<pid>-<n>.wav` in the directory, which must exist. |

The absolute directory starts with a drive (`C:\` or `C:/`) or `\\`.  A value that means
nothing plays to `null`, with one line.  A stream follows the default device: when it
changes, or the device is unplugged or disabled, the sound moves to the new default
device within about a second; with no device the stream plays to the clock, so that a
player's clock and its writing go on, and tries the device again each second and when
Windows says a device came.  A stream is never lost, so `kl_audio_stream_dispatch` does
not return `EPIPE` and no `KL_AUDIO_EVENT_LOST` comes.  `kl_audio_stream_open` does not
wait for the device: the stream starts on the clock and moves to the device as soon as it
opens.  A control that answers `ETIMEDOUT` (the thread was held up by a slow device) is
still carried out later, and the next control answers `EAGAIN` until the thread takes it.  The time of `kl_audio_stream_position`
is in the nanoseconds of the performance counter, the clock libbrowser's monotonic time
uses.  What the sound is doing is printed on the standard error and to the debugger, as
lines that start with `keiland: sound:`.  The system's audio controls (`kl_system_audio_*`)
are Windows' own settings and are stubs here.  The design is in
[the audio architecture](../../docs/architecture/audio.md#63-libkeiland-without-a-keiland-compositor).

### Security keys

The calls of `<keiland/keiland_security_key.h>` work.  Windows itself carries an operation
out, in its own dialog, through `webauthn.dll` (Windows 10 version 1903 and later), which
`security-key-call.c` loads from the system directory only and calls from a worker thread;
`security-key.c` checks the request and ends the operation in `kl_app_dispatch`.  The
dialog asks for the PIN and lists the accounts, so the program sees neither, and it also
offers Windows Hello and a phone where the system has them: `kl_security_key_capabilities`
answers `KL_SECURITY_KEY_AVAILABLE | KL_SECURITY_KEY_PLATFORM`, and 0 without a usable
`webauthn.dll`, where `kl_security_key_start` returns `ENOTSUP`.

After a dialog that may have shown ended without success (refused, failed or cancelled),
the next operation is refused until the person presses a key or a button, or puts a finger
or a pen down, in the window it names.  An operation whose window is not in front is
refused at once (`KL_SECURITY_KEY_ERROR_NOT_ALLOWED`); it does not wait for the window to
come to the front, as Keiland's compositor does.  A sign-in's answer does not tell how the
authenticator was reached: its transports are 0 and its attachment is any.

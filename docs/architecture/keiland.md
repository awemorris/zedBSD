# Keiland desktop environment

This document describes Keiland from the outside: what it is for, how it is
divided, which interfaces are stable, and what a user and an application see.
It does not describe internal implementation.

## Purpose

Keiland exists to build a new kind of desktop: one that joins a touch UI/UX
and the conventional desktop UI/UX into one environment. Commercial desktops
such as macOS and Windows have not achieved this. They either keep a
mouse-and-keyboard desktop with touch added on top, or switch to a separate
tablet mode. Keiland treats a finger, a pen, a mouse and a keyboard as equal
ways to use the same windows, menus and system controls.

Two design choices follow from this aim and run through the rest of the
document:

- **One desktop, not a set of cooperating programs.** Parts that other
  environments run as separate processes, such as the on-screen keyboard, are
  part of the compositor. The desktop is meant to feel like one thing.
- **Portability is a design goal, not an afterthought.** Keiland runs as the
  native desktop of zedBSD and is also ported to Windows, Linux, and FreeBSD.
  Everything that differs between operating systems is kept behind defined boundaries.
  The client toolkit (`libkeiland`) is decoupled from the compositor, enabling
  applications like the Keiland Browser to run natively on Windows as well as
  Unix platforms.

## Desktop modes

Keiland has two desktop modes. The one being built now is the tablet mode;
the phone mode is planned.

**Tablet mode** is for tablets, laptops and desktops with a screen of about
7 inches or more.

- A window can move between maximized and windowed without a break.
- When a window is maximized, its titlebar docks into the dock bar (the
  system bar at the top of the screen).
- The UI is designed for a touch screen first, and it can also be used with
  a trackpad, a mouse and a keyboard.

**One window at a time.** `--single` is a form of the tablet mode for machines
with a small screen. Every application's window is maximized from the start, and
each display shows only one of them; dialogs, menus, notifications and the
on-screen keyboard show over it. App Home, Alt+Tab, Wiseview and the bar switch
between windows. Minimizing or closing the window shows the next one, or the
desktop when there is none, and a window of a fixed size stands in the middle.
Nothing floats a window, puts it in a half or arranges it. It is an option of
the compositor's start only, written in the session's script, with no setting.
It is the ground the phone mode will be built on; the phone mode itself is still
planned.

**Phone mode** is for touch screens up to about 6 inches.

- Only one application is shown at a time, always maximized.
- Several windows cannot be shown side by side.
- There is a dock bar, but it is too narrow to show the application's menus.

**Game mode** is for fullscreen games, emulators, and high-performance 3D applications.

- The application renders directly via native **Vulkan**.
- When fullscreen, the compositor engages **direct scanout**: the application's
  Vulkan swapchain buffer is assigned directly to the display scanout hardware,
  bypassing compositor rendering passes entirely.
- Delivers zero compositing latency, optimal frame pacing, and hardware Variable
  Refresh Rate (VRR) support.

### Application lifecycle messages

The compositor and applications exchange these messages, so that the same
application can run in both modes.

From the compositor to an application:

- The application goes to the background. Its process is stopped.
- The application comes to the foreground. Its process runs again.
- The application is terminated, by a manual kill. The system does not kill
  an application because memory runs short.
- The screen size changes, for example when an external display is connected
  or a foldable display is opened or closed.

From an application to the compositor:

- Which modes the application can run in: phone mode, tablet mode, or both.
- A request to keep running while in the background. This is honoured only in
  tablet mode.

## Layers

| Layer | What it is | Who uses it | Stability |
| --- | --- | --- | --- |
| Applications | Programs with windows: Files, Settings, Terminal, Notes, the browser and others, plus X11 programs through the X server | The user | — |
| [libkeiland](../../include/libc/keiland/keiland.h) | The public C library of the desktop | Applications | **Stable public API** (`KL_VERSION`) |
| Standard Wayland and Vulkan | Core Wayland, `xdg-shell` and other standard protocols; Vulkan for drawing | Applications | Upstream standards |
| Keiland's own Wayland extensions | `kl_*_v1` protocols (and `xdg_menu_manager_v1`) spoken between libkeiland and the compositor | libkeiland only | **Internal**; may change at any time |
| Keiland compositor | The Wayland compositor: windows, input, system bar, on-screen keyboard, input method host | — | — |
| [libkeiland-backend](../../userland/desktop/wayland/backend/keiland-backend.h) | Everything in the compositor that differs between operating systems | The compositor only | Internal, compile-time interface |
| Operating system | zedBSD, Linux, FreeBSD, or Windows: kernel, GPU driver, network and sound services | The backend | — |

## Wayland compositor and protocols

Keiland is a Wayland compositor. It speaks the standard protocols an ordinary
Wayland client expects: core Wayland (`wl_compositor`, `wl_shm`, `wl_seat`,
`wl_data_device_manager`, subsurfaces), `xdg-shell` with popups and
positioners, server-side decoration (`zxdg_decoration_manager_v1`), cursor
shapes, primary selection, the tablet protocol (`zwp_tablet_manager_v2`),
`zwp_text_input_v3`, the input method and virtual keyboard protocols for
the system's input method, and `xdg_activation_v1` (a program brings its
window, or a running copy's window, to the front with a token the desktop
gave it when it started it). An unmodified GTK, Qt or SDL client runs as a
normal Wayland window.

The parts of the UI/UX that only Keiland has are carried by its own
extensions, for example:

| Extension | What it carries |
| --- | --- |
| `kl_titlebar_manager_v1` | The window's titlebar presentation: menu, controls (navigation, breadcrumb, search, view selector) or tabs |
| `xdg_menu_manager_v1` | The application's menus as a tree of items, drawn by the compositor in the titlebar or the system bar. The compositor takes a shortcut's keys and chooses its item; an arrow without a modifier that is held chooses it again after the keyboard's delay, at its repeat rate |
| `kl_glass_manager_v1` | Which parts of a surface stand on the desktop's frosted glass, and whether the glass blurs what is under it |
| `kl_desktop_manager_v1` | The desktop surface (the icons of the user's desktop folder) between the wallpaper and the windows |
| `kl_edit_manager_v1` | Editing operations (copy, paste, select all) that the system UI can ask a window to perform |
| `kl_keyboard_inset_manager_v1` | How much of a window the on-screen keyboard covers, so the window can keep the caret in view |
| `kl_ime_status_manager_v1` | The input method's state (language, mode) for the system bar's indicator, and the on-screen keyboard's predictions: the compositor asks for the words a reading starts and has the word chosen learned (version 2) |
| `kl_input_mode_manager_v1` | What the keys type in a text input now (the [input mode](#input-mode-of-a-text-input)), so that the application can show it |
| `kl_theme_v1` | The desktop's appearance, light or dark, the accent the user chose (version 2) and the theme's colours (version 3): told when a client binds it and again whenever the user changes them, so that applications draw in them and redraw when they change |
| `kl_security_key_manager_v1` | A sign-in or registration with a security key (WebAuthn): the compositor shows its own dialog and speaks to the key; the application gets only the result |

The user's desktop folder is the one `XDG_DESKTOP_DIR` of `user-dirs.dirs`
names (in `XDG_CONFIG_HOME`, else `~/.config`), and `~/Desktop` when it names
none. One header reads it, `userland/desktop/user-dirs.h`, and Files (the
desktop's icons, the sidebar and the Go menu) and the file chooser use it.
Only `~/Desktop` is made when it is not there; a folder named elsewhere is not
made.

While the desktop folder is one of an online account, the file has three lines:
`XDG_DESKTOP_DIR` with that folder, `KEILAND_DESKTOP_ACCOUNT` with the account
and `KEILAND_DESKTOP_LOCAL` with this computer's folder, which turning it off
puts back. Only `userland/desktop/user-dirs-write.c` writes these lines, under
a lock and by renaming a new file over the old one; every other line stays
byte for byte.

Files looks at the file every two seconds (`files/desktop-folder.c`) and
changes the desktop once nothing is being done on it. An account's folder can
be shown when a cloud storage folder of the same account (as the sync daemon
tells) is that folder or holds it; the folder itself is not asked about, since
a folder a server holds could hold up a window. Until then nothing of it is
read or laid out. The icons' places are kept per folder:
`keiland/desktop-layout` for this computer's and
`keiland/desktop-layout-<account>` for an account's.

### Input mode of a text input

`kl_input_mode_manager_v1.get_mode` makes a `kl_input_mode_v1` for one of the
client's `zwp_text_input_v3` objects. The compositor sends it `mode` when it is
made (0 included) and then each time the value changes, compared once a pass of
its main loop. A value a client does not know is to be taken as 0.

| Value | What the keys type |
| --- | --- |
| 0, direct | The characters themselves |
| 1, kana | Kana, which the input method converts |
| 2, compose | Another language's input method composes |

The value is 0 when there is no input method, it has not started or it is passed
by, or it does not serve that text input (a secret field, the lock screen, App
Home, or the compositor's own field having the keyboard). Otherwise the
language chosen decides:

| Language ID | Value |
| --- | --- |
| `direct`, `skk-wide`, `skk-latin` | 0 |
| `ja`, `skk`, `skk-katakana` | 1 |
| `zh` and every other | 2 |

The language chosen is the one the compositor last asked the input method for
(`kl_ime_status_v1.select`) while the answer is awaited, else the one the input
method told. The input method answers each `select` with exactly one
`language`, also for an ID it does not have and for the language it has
already; the compositor relies on this.  An input method passed by is only
late: its answers are still awaited, and are forgotten only when it is gone.

The object is told nothing more once its text input is destroyed.

#### The caret in kana input

While the value is 1 (kana), a caret that would be drawn as a bar is a block
over the next character instead, so that the user sees before typing that kana
will come.  The other values keep the bar.  The rules, which every program that
draws its own caret follows:

- The block is drawn where a bar would be: with nothing composed and nothing
  selected, and while a text is composed, at the input method's cursor (which
  takes the selection's place). A segment being converted has no caret, and a
  field that takes no input method (a secret or a plain one) never has a
  block.
- It covers what one press of the Right key moves over in the text as shown
  (the composed one in it), as far as that character is drawn; at the end of
  the text or of a line it is one full-width character (1 em).  A character of
  no width keeps the bar.  So the block keeps its size from one letter typed
  to the next.
- It is filled with the caret's colour, and the character shows in it in the
  ground's colour.  Its top and height are the bar's.

libkeiland's field and text area draw it (rounded by 1.5 px), from
`kl_window_text_mode`, and so do:

- Text Editor: over the next character's cells (two at a line's end, two at
  most over a tab), the character in the current line's ground; its blink
  starts again when the mode changes.
- The compositor's own fields, from the mode kept for its drawing: a title
  bar's field in the ink, the character in the ink's opposite; App Home's
  search, one full-width block after the text typed and composed.
  `wayland/compose-text.c` draws the block over a composed character, and the
  caller the one after the last.
- Browser: a page's text field, text area and editing host.  The block is of
  the caret's colour (`caret-color`, none when it does not show), the
  character in black or white, whichever contrasts more, and the line of a
  field scrolls to show it whole.  While text is composed it covers the next
  character of the shown text, in the composed one or after it, over the
  composed text's grounds; at a line's end of an editing host it stays the
  caret's colour.  Over a character narrower than half of one (0.5 em: a
  space, an i, an l) it is half a character wide, reaching away from the caret
  over the text beside.  Where the page's text does not show (a clear text
  over which the page draws its own) the block has half the caret colour's
  alpha and no character is drawn in it, so that what the page shows there is
  read through it.  A vertical line keeps the bar.  The program tells its view
  with `browser_view_text_mode`, and no page script hears of it.
  `browser_view_compose` takes an end of -2 as the composed text on no ground
  (below): the page draws no ground and no underline for it.
- Terminal: the block cursor turns blue and covers the next character, two
  cells where only blanks follow (one at the right edge).  While text is
  composed the block is at the input method's cursor: over the composed
  character there, or after the last over the grid's cells (two blank cells
  over the right half of a full-width character and in the search bar; a thin
  bar past the grid's right edge).  It stays the ordinary cursor while
  something is selected or the search bar takes the keys with nothing
  composed.

**These extensions are not an application interface.** An application never
binds them itself. libkeiland wraps every one of them, and the protocols are
an internal implementation detail between libkeiland and the compositor: a
protocol can be renamed, versioned or replaced in any release, as long as the
libkeiland API it serves keeps its meaning.

**The plain look.** When the compositor runs the plain look (without the glass
look, for a machine whose GPU cannot draw the glass), it is limited. The one
option that starts the compositor in this look is `--plain`, for development;
otherwise a compositor comes to it only as what it falls back to when the GPU
cannot draw the glass. The compositor does not advertise `kl_glass_manager_v1`
and refuses a bind of it, so a client draws its windows on an opaque ground of
its own. It draws no titlebar and no other decoration of a window, although
`kl_titlebar_manager_v1` is still advertised, because a client that asks for
a titlebar must not fail to start. A client that already holds a glass when the
compositor falls back from the glass look to the plain look (after the GPU is
lost) keeps it, and its clear parts show what is under the window.

**The solid look.** The solid look is the glass look drawn without its
transparency, for a machine on which blurring is too much to ask. Everything
the glass look has is there (the same windows, panels, title bars, bars, App
Home and menus, and the same shadows), but nothing is blurred, nothing shows
through, and the wallpaper is one plain colour: the compositor draws every glass
shape as an opaque grey (a dark glass as a dark grey, and white glass in the
dark appearance as the system bar's black, below), draws no blur, makes the
windows' opacity 1 and their panels opaque, and refuses a chosen wallpaper
(the wallpaper already chosen stays in the settings for the glass look). A client sees
no difference from the glass look: it binds `kl_glass_manager_v1` as before and
draws its glass parts clear, and the compositor paints them opaque.

A compositor started with no look option draws the glass look. The
`desktop.look` setting (0 glass, 1 solid; Settings, Appearance) chooses between
it and the solid look. The compositor's `--glass` and `--simple` hold against
the setting, `--simple` asking for the solid look; `--glass` beside `--session`
only names the default and the setting decides, because the session script of
an earlier release gives the two together. The setting is read when a session
starts, so a change takes effect at the next sign-in. The login screen is
always the glass look, because the setting is not read before the user is
known; the lock screen of a session is drawn in the session's look.

**The dark appearance's black.** The dark appearance has one black, the system
bar's. White glass (every channel of its colour 0.9 or more), which is the
ground of the windows, title bars, menus, notifications and other popups, is
drawn dark as the bar's own glass: the same bluish black, covering at least as
much of the scene as the bar does. In the solid look it is the opaque
`#191e27`, the bar's black without the lighter middle the bar has, and the
plain look, which has no glass, draws the bar in `#21262f`, the average of the
glass bar across its width. The rule is in one place (`glass_ground_dark` in
`userland/desktop/wayland/glass.c`) and holds in all three looks. An
application's own dark grounds (`kl_theme`) lie in the bar's range, and what it
draws over the glass is a faint white, never a black. The white edge the
compositor draws round glass is about a third as strong on dark glass as on
light glass (`GLASS_DARK_EDGE`), so that it does not read as a hard line. The
solid look, whose light glass has no edge, draws that edge over its dark grounds
as a line (`glass_solid_rim`).
In the dark appearance the edge of a window's panels, and of a body without
panels, is drawn over the application's image (`kwl_panels_rims` in
`userland/desktop/wayland/panels.c`): an application may fill a panel with its
own opaque ground, and a dark window over another could not be told from it.

A field and a lit button in a title bar (`kwl_titlebar_ground`) are the bar's
black without the scene behind it, so they lie a little deeper than the title
bar and are not a plain black. A lit button's label is there in the accent made for
text, as on every dark ground. The input method's candidates follow the
appearance too. System Monitor is dark in both appearances; in the dark one its
grounds are the theme's.

Under the pointer, a title bar's buttons, controls and menu names have a white
ground in the light appearance. The solid look's title bar is white itself, so
there the ground is the system bar's lit colour (`lit` of
`kwl_glass_bar_colours`), a faint grey.

These do not follow the rule:

- glass of another colour, which has its lightness turned over as every other
  colour of little saturation has;
- glass of no colour, which only blurs: the gaps between a window's cards, and
  the ground of Wiseview. It takes no colour and is never whitened. It shows
  the blurred scene, darkened over a bright one as all dark glass is, so that
  no gap between dark cards is a light band;
- the wash over the whole login or lock screen, which is turned over too, so
  that the card stands out from it;
- glass drawn in its light colours for a client that does not know the
  appearance, glass that is dark in both appearances, and the places that keep
  their own colours (the system bar and App Home);
- the grey (`#383e4a`) of what must stand out from the black: the on-screen
  keyboard's acting keys, and the disc of a corner gesture off its diagonal.

The light appearance is not affected by any of this.

**The theme's colours.** The compositor is where the desktop's colours come
from, and applications draw with the ones it tells. Version 3 of `kl_theme_v1`
tells five, each as a role and a colour: the window's ground, a card on it, the
card's edge, the text, and the quieter text. They are told after the appearance
and the accent, and the event `done` ends the telling. libkeiland keeps what it
is told until `done` and then changes its theme once, so a frame never mixes
two appearances, and a program is asked to redraw once, only when something
changed.

The five colours of each appearance are in one table,
`userland/desktop/artwork/theme-colors.h`, which both sides are built with: the
compositor sends the table, and libkeiland's theme has the same values. So a
program looks the same when nothing tells it the colours: with a compositor of
an older version, on an ordinary Wayland compositor, on Windows and on Android.
A role libkeiland does not know is passed over, and a role that was not told
has the table's colour. libkeiland binds the version that the compositor, itself
and the loaded Wayland library all describe; an object of version 1 or 2 is
told no colours.

Every other ground of the theme (its lower ground, panel, sidebar, controls,
separators and quiet marks) is libkeiland's own and moves with the ground told:
each channel by the difference between the ground told and the table's. A
program's own grounds move in the same way when it chooses them with
`kl_theme_follow`. The faint white an application draws over the compositor's
glass belongs to the glass, and does not move.

## libkeiland: the stable public API

[libkeiland](../../include/libc/keiland/keiland.h) is the one interface an
application uses to reach anything Keiland offers beyond standard Wayland and
Vulkan. Its API is public and stable. `KL_VERSION`, in
`<keiland/keiland_version.h>`, is 140 now. It goes up by one with each change
that adds to the API, and the comment above it says what each version added.
`kl_version()` reports the version of the library actually loaded, so a
program can detect an older library.

The API covers the UI and also settings of the whole system. Its families
include:

| Family | Examples |
| --- | --- |
| Window UI | System Menu (`kl_menu_*`), titlebar presentation (`kl_titlebar_*`, including sheets), context menus, glass panels, the desktop surface, window operations |
| Appearance | The desktop's appearance, light or dark (`kl_theme_*`): the colours of the current theme, a program's own colours chosen by the appearance (`kl_theme_choose`) or moved with the desktop's ground (`kl_theme_follow`), and a notice to redraw when the user changes it, carried by `kl_theme_v1` |
| Touch | The touch motion, the scroller and the gestures (`kl_motion_*`, `kl_scroller_*`, `kl_gesture_*`), so that a finger feels the same in every program |
| Input | The keyboard inset of the on-screen keyboard, editing operations |
| Widgets | The widgets' input (`kl_ui_*`): each frame records the parts that take input. A change of the widget under the pointer names only the widget lit when the last frame was drawn and the one lit now, however many the pointer crossed in between; with the application's own changes (`kl_ui_damage`) they are taken as a few parts of the window to draw and show (`kl_ui_take_frame`, `kl_window_present_parts`). A part that draws the same with the pointer on it, such as a picture a press drags, is recorded with `kl_ui_hit_still` and asks for no drawing |
| Video | A video shown under a window (`kl_video_*`, `kl_window_video_caps`, `KL_WINDOW_VIDEO_CAPS`): the window's frame has a see-through hole, and the decoded picture of the GPU is shown below it in a surface of its own, so that the compositor's overlay plane can show it without a copy. The compositor's `kl_gpu_buffer_v1` tells what the overlay can show; a program offers its pictures, and cuts the hole, only while it tells NV12. Where the compositor has no such overlay (Linux, FreeBSD, an ordinary Wayland compositor, Windows, Android) the calls answer `ENOTSUP` and the program draws its video itself |
| System | The network, including Wi-Fi control, saved keys, links and DNS (`kl_system_network_*`); the sound output's devices, volume and mute (`kl_system_audio_*`) and audio streams (`kl_audio_*`); the desktop's settings (`kl_settings_*`); recent files (`kl_recent_*`); sign-in and registration with security keys (`kl_security_key_*`); the user's external online accounts and named secrets (`kl_online_accounts_*`, `kl_secret_*`, [Online accounts](online-accounts.md)) |

A call is handled in one of three places, and the application does not need to
know which:

- **In libkeiland itself**, for example the touch motion and scroller
  calculations, or reading the desktop's preferences.
- **Bridged to the compositor** through the internal extensions, for example
  a menu the compositor draws, or a system setting the compositor owns.
- **Sent to the account daemon**, for the external online accounts and the
  named secrets alone. libkeiland talks to `accountd` over its local socket and
  not through the compositor, so that a stored secret or a token given to a
  program does not pass through it; see [Online accounts](online-accounts.md).
  This is the only daemon libkeiland connects to on zedBSD.

How a system call is carried out differs per operating system (for example
how Wi-Fi is controlled on zedBSD, Linux and FreeBSD). That difference stays
below libkeiland; the call's meaning does not change.

### Scrolling: a finger on the screen and on a touch pad

Every program's scrolling comes to libkeiland's scroller (`kl_scroller_*`, and
`kl_scroll_*` over it), which keeps the position and does what happens after
the fingers lift: the inertia, the pull past an end and the return. The
compositor sends the moves of a touch pad's two fingers as Wayland axis events
with the source `finger`, and any acceleration of those moves is the
compositor's work, done before libkeiland sees them, because only the
compositor knows the pad's millimetres. The inertia is the program's side's,
because only it knows the ends of its content and the times of its frames; a
compositor that made a momentum of its own would double the one of a program
that has its own, and could not rebound at an end. A program that takes the
window's fingers as its pointer itself also hands their throw to the scroller
(`kl_scroller_press`, `_drag`, `_release`), so that a swipe glides as
everywhere else.

The two kinds of finger move differently:

| | A finger on the screen | A touch pad's two fingers |
| --- | --- | --- |
| Speed at the lift | The caller's (the gesture's) | The mean of the last 40 ms of moves; none when the fingers rested 40 ms |
| Throw | From 100 px/s, at most 20000 px/s | From 14 px/s, at most 20000 px/s, started up to 20 ms back, at the last move |
| Slowing | 0.998 of the speed kept each millisecond, ending at 10 px/s | The momentum below |
| A throw that catches a glide (within 400 ms and 30 degrees) | Adds `min(c, 0.000816 c^1.967)` of the caught speed `c` | Adds all of `c` |
| Rubber band `L c d / (c d + L)` | `c` = 0.55 | `c` = 0.26 |
| Past an end | `(d0 + (v0 + 10 d0) t) e^(-10 t)` of the distance that shows; a glide hands on at most 5000 px/s | `(d0 + 0.31 v0 t) e^(-12.5 t)` of the distance that shows |

Both inertias are worked out in steps of 1/60 s, a line between the steps, so
the same time gives the same place however the frames fall.

The touch pad's momentum (`scroll-pad.c`) works on the speed of the fingers
on the pad, not on the screen's: the speed thrown is turned back into the
fingers' through the gain curve, the fingers' speed keeps 0.975 of itself
every 8 ms (less below 15.9 mm/s, and it ends at 1.9 mm/s), and each step of
1/60 s keeps what its parts of 8 ms keep, its way on the screen the gain of the
speed at their middle. So it falls fastest where it is fast
and ends short, as on macOS. The gain curve and the decay come from Apple's
published scroll acceleration tables and published source; the rebound's
values are those of Chromium's macOS overscroll. The position is a function of
the time alone, so frames may come unevenly. A move of no distance
(`kl_scroller_axis` with 0, 0) presses the scroller too, so it stops content
that glides. An inner scroller of a page that snaps to its rest is left where
the fingers held it, without the momentum made up at the lift.

A finger that rests on the screen trembles by up to about three pixels from end
to end, and the content must not. `kl_scroller_drag` therefore moves the content
behind the finger on a slack string of one and a half logical pixels on each
axis (`SCROLL_STILL` in `scroll.c`): within it the content stays, beyond it the
content goes exactly as the finger does. Nothing jumps as a move starts, the
content is never more than one and a half pixels behind at any speed, and a turn
back is followed after three pixels. A filter over time is not used: it only
makes the trembling smaller, lags behind a slow finger by more, and needs the
frames' times. The gesture's points and the speed at the lift are left as the
screen reported them, so writing, sliders and the dragging of files do not
change; Settings holds the sliders and the display cards a finger drags on a
slack string of the same length of its own (`ui_drag_place`). A touch pad's
moves are followed whole.

Positions are logical pixels unless a program says how much of its positions
one logical pixel is (`kl_scroller_set_scale`, `kl_scroll_set_scale`,
`KL_VERSION` 140): every speed and distance above is then measured with it.

### Text under a finger

A view of editable text (`kl_ui_text_region` with its `kl_text_touch`, which
Text Editor's body uses) and the fields and text areas of `kl_ui` follow the
same rules. A selection's handles are records of the frame (`UI_KIND_HANDLE`)
in both, so a finger finds them the same way. A mouse and a touch pad are not
changed by any of this.

| # | What the finger does | What happens |
| --- | --- | --- |
| 1 | Drags over the text | The content follows it and flies on after the lift, stretching past an end and returning. The caret, the selection, its handles and the bar stay (they move with the text) |
| 2 | Touches content that is flying | Only stops it, whether it lifts or stays 500 ms; a drag then scrolls. Every long press of `kl_ui` does the same |
| 3 | Is held 500 ms on text | The word is selected, with a handle at each end and the bar |
| 4 | Goes on to drag after that | The selection's end follows as if its handle were held; the lift shows the handles and the bar. Fields do the same |
| 5 | Drags a handle | That end moves; near the top or bottom edge the content scrolls by itself |
| 6 | Touches around a handle | A knob that shows is held from within 22 units of its centre (at the window's scale), within the area where handles show (the text and a knob's width beside and below it); of two knobs, the nearer; a hidden knob is not held |
| 7 | Taps or holds a handle | Nothing |
| 8 | Taps inside the selection | The bar is hidden or shown. A tap outside puts the caret, a double tap selects a word |

A long press on empty space keeps its meaning (the context menu in Text
Editor, the bar with Paste in a field), and a drag after it scrolls.

### The text of a field

A `KL_WINDOW_CONTROL_TEXT` or `KL_WINDOW_CONTROL_DONE` input holds at most
`KL_WINDOW_TEXT_MAX` bytes of the field's text and is cut there.
`kl_window_control_text` (`KL_VERSION` 129), called with the input as it is
taken, reports the whole text, or `NULL` when it can no longer be had and the
input is to be left alone (the Windows and Android backends keep no whole
text and report the input's own).

### The text an input method composes

A `KL_WINDOW_TEXT_PREEDIT` input holds at most `KL_WINDOW_TEXT_MAX` bytes of
the composed text and is cut there, while the input method may compose up to
`KL_WINDOW_PREEDIT_MAX` bytes (the protocol's longest string).
`kl_window_preedit_text` (`KL_VERSION` 131) reports the whole text, with
`begin` and `end` as byte offsets in it. A program that keeps an input, or
builds one again from its own queue, carries its `code` along, which names the
whole text; when it can no longer be had, the input's own cut text is
reported (the Windows and Android backends keep no whole text). The widgets
(`kl_ui`) take the whole text, and when the keyboard's focus leaves a widget
while something is composed in it, they commit all of it there.

A page of the Browser does the same: when it loses the keyboard (another
window, another tab, the location's field, the find bar), the text composed in
its field stays there once, `compositionend` is told before `change` and
`blur`, and its text input gets a new session, so that the same text committed
late by the input method is dropped.

When Text Editor opens a dialog or the file chooser, it first puts the text
being composed into the document as one step of undo. It then turns the text
input off once, so that the input method ends its composition.

### Choosing more than one file

`KL_FILE_CHOOSER_MULTIPLE` (`KL_VERSION` 138), added to Open or Media, lets
the user choose several files of one folder: a click chooses one, Control adds
or takes away, Shift chooses a range, a finger's tap adds or takes away, and
Control+A chooses all. The main button counts them and answers them all in the
list's order, which `kl_file_chooser_count` and `kl_file_chooser_path` report.
A double click answers its file alone, a double tap all those chosen. Another
folder or filter forgets the choice, which never spans folders.

### What the keys type

`kl_window_text_mode` (`KL_VERSION` 132) reports what the keys type in the
window's text input now: `KL_TEXT_MODE_DIRECT`, `_KANA` or `_COMPOSE`, the
[input mode](#input-mode-of-a-text-input) the compositor told.  It is DIRECT
while the text input is off, for a window without one and on a system that
does not tell, so that no old value is seen after a field is left.  A change
of the value while the text input is on, whether the compositor told it or the
text input was turned on, queues one empty `KL_WINDOW_TEXT_PREEDIT` (none while
a text is composed; its end draws again anyway).  So does the keyboard leaving
the window while the mode was not DIRECT, so that the window draws its caret as
a bar again.  A composed text that comes once the text input is off is
dropped.  No new kind of input is added: every program already draws again for that one.  A program does not
read the value at an input: it reads it once a pass of its loop, after taking
the inputs and turning its text input on or off and before drawing, and draws
again when it differs.  The widgets (`kl_ui`) read it as they draw.

### How composed text looks

Every program and the compositor show composed text on a background colour,
with no underline: one ground for the reading being typed and for the segments
not being converted, a deeper one for the segment being converted (the range
between `begin` and `end`; `begin` equal to `end` is the input method's cursor,
a thin bar or a kana block, and negative offsets hide it). The ground and the
ink of a state
are always used together, so that a theme's or a page's own text colour never
stays on them:

| State | Light text: ground / ink | Dark text: ground / ink |
| --- | --- | --- |
| Reading, or a segment not converted | `3a5a98` / `dcdfe6` | `b6d2f5` / `1f2328` |
| Segment being converted | `93c5fd` / `101828` | `2563eb` / `ffffff` |

The set is chosen by the colour of the field's text as it shows on screen
(a light text takes the first column), not by the appearance. The table, the
choice and the rule that fits the offsets to the text a program holds (cut to
its length, moved back to a character's first byte) are the header
`userland/desktop/artwork/compose.h`, which the compositor, libkeiland, Text
Editor and Terminal share. The compositor draws its own fields (the title
bar's text field and Home's search) with `wayland/compose-text.c`, which turns
the choice over where the dark appearance turns a grey ink over. Terminal's
high-contrast theme keeps its own colours (the selection's background, the
segment reversed).

A text may also stand on **no ground**: an `end` of -2 (`KA_COMPOSE_BARE`,
`KL_WINDOW_PREEDIT_BARE` since `KL_VERSION` 139) is a cursor at `begin` in a
text written in the field's own ink, with no ground and no underline. SKK's
engine sends it, since its reading's and candidate's marks already show what
is composed, and its letters of a kana come and go with each key. The
compositor gives the mark only to a client that has a mode object
(`kl_input_mode_v1`, so a Keiland one); another client hears `end = begin`.
The on-screen keyboard's own reading keeps its ground.

### Clipboard

`kl_window_copy` and `kl_window_paste` deal in text. `kl_window_paste` waits
for the owner of the selection, inside the call, and cuts what does not fit
the caller's buffer. A text that did not come whole (its owner took longer than
two seconds, or died while it wrote) is not pasted at all: the call gives
nothing, as `kl_window_paste_primary` does.

The calls by type (`KL_VERSION` 123) never wait and never cut; the contract is
the comment in [keiland_window.h](../../include/libc/keiland/keiland_window.h):

- `kl_window_copy_items` makes items of a type the clipboard and returns
  whether it did; a copy that fails leaves the last one (on Windows, a failure
  after the clipboard was emptied leaves it empty). On Wayland every item is
  offered under its own type (`KL_VERSION` 130): the first `text/plain` is the
  text (offered as `text/plain;charset=utf-8` and `text/plain`, which
  `kl_window_paste` and the drag's text use), and up to eight other types
  beside it; a copy may have no text. A type that is empty or longer than 255
  bytes, `text/plain;charset=utf-8` and the secret hint's name are left out.
  Windows and Android offer `text/plain` only. `KL_COPY_SECRET` asks the
  clipboard's history not to keep the copy, where the system can be asked: on
  Wayland the source also offers the password managers' type
  `x-kde-passwordManagerHint` (whose data is the word `secret`, never the
  text), which Keiland's history honours and other compositors pass over; the
  Windows layer marks the copy, and fails it where it cannot; the Android
  layer does not ask yet.
- `kl_window_paste_start` gives the paste a number; on Wayland the clipboard
  is asked for any type it offers, by name (the primary selection, and Windows
  and Android, for `text/plain` only). Its end is a `KL_WINDOW_PASTE` input
  (the number and 0 or an `errno` value) that a later dispatch queues, never
  the call itself, and that is kept until the input queue has room.
  `kl_window_paste_data` lends the bytes until `kl_window_paste_end`, which
  also gives up a paste under way and takes its input out of the queue.
- The data comes whole or not at all: longer than the caller's limit is
  `EFBIG`; an owner that sends nothing for a second, or takes longer than
  ten, is `ETIMEDOUT` (on Windows a paste has one second from its start). A
  window has at most eight pastes. On Wayland a pipe ends the same way when its
  owner has finished and when it has died part of the way through, so after the
  end of more than 512 bytes (which a pipe takes whole or not at all) the
  compositor is asked three times, one `wl_display_sync` after the other; a
  selection that has lost its owner by then is `ECONNRESET`. A program that
  offers a longer text and exits as soon as it was read fails the same way.
- What the clipboard holds, and how long it is, is never written to a log
  (the compositor's diagnostic interface is the one exception, see *Typed text
  in logs*).

How each system carries them out:

- **Wayland** (zedBSD and both kinds of Wayland compositor): data offers and
  pipes that do not block, read and written from the dispatch, at most 1 MiB
  of a paste per dispatch. A program that reads the window's copy slowly does
  not stop the window either: what it does not take at once is written later
  from a copy. It is given up after ten seconds in which the reader takes
  none, and at last after a time that grows with its size. At most eight such
  copies are on their way; a ninth reader is sent nothing.
- **Windows**: one worker thread for the process reads the clipboard, since
  the owner may make the data only when asked; reads wait their turn in the
  order asked. The primary selection is the
  application's own.
- **Android**: the copy the Java side told the process of answers at the next
  dispatch.
- A window hears a drag of any type when it accepts `KL_DROP_ANY`
  (`KL_VERSION` 136); it then answers for the ones it does not take.
  The names of every type the drag offers are told
  (`kl_window_drop_offer_types`, `KL_VERSION` 137), and what was dropped is
  read by one of them (`kl_window_receive_drop_type`), several in turn; all the
  reads of one drop wait five seconds together for the source.

#### Files chosen for a page

A page asks for the person's files through an `<input type=file>`.  Its
activation (a click, a key or a script's `click()` after an action of the
person's) reaches `page/file.c`, which asks the program with the
`choose_file` callback; the program answers with absolute paths through
`browser_view_files_answer`.  `page/file.c` reads the files on a parse
thread and makes a `File` of each in the page, which then hears `input` and
`change`, or `cancel` when nothing was chosen or the files are the ones it
had.

Only regular files are read, at most 1000 of them and 256 MiB together;
when one cannot be read, nothing is put into the input and the console says
so.  A page never learns where a file is: it gets each file's name, size,
time, type and bytes.  What an input holds is kept in its `struct
dom_control`, and a `FileList` never changes once it is made.

An input with `webkitdirectory` asks for a folder instead, and `accept` is
not applied.  The parse thread walks it, each folder's names in the order of
their bytes and a folder's files where the folder is; a link to a folder, a
pipe or a device is left out, a link to a regular file is read, and folders
more than 64 deep end it as too many files do.  Each `File` has its path from
the chosen folder, that folder's name first, as `webkitRelativePath`, which a
multipart form also sends as the file name.

The browser's shell (`shell/files.c`) opens libkeiland's file chooser over
the window for the front tab's page, one chooser a window at a time, and
takes no input of the page's meanwhile.  Leaving the tab cancels the
request.

For now one file or one folder is chosen at a time, and a file input in a
frame of another agent opens nothing.

#### The clipboard in the browser engine

`libbrowser` reaches the clipboard only through its program: the `clipboard`
callback asks (`BROWSER_CLIPBOARD_READ`, `ASK_READ`, `WRITE`, `CANCEL`) and
`browser_view_clipboard_answer` answers, at once or later. The contract is in
[browser.h](../../include/libc/browser/browser.h). Without the callback the
keys of the clipboard do nothing and scripts are refused.

`ASK_READ` is a script's read that the person has not allowed yet: the program
asks them, and if they allow it, answers with what a read gives. The answer
tells what they did: `EACCES` they refused; `ECANCELED` the question went away
without an answer (the Browser App says so only when the person closed it);
`0`, `ENOENT`, `EFBIG` and `ETIMEDOUT` they allowed it; anything else
(`ENOTSUP` from a program that cannot ask, `EPERM`) nobody was asked, and the
page's next read asks.

The types between the engine and its program are `text/html`, `image/png`,
`image/svg+xml`, `application/x-keiland-web-data` and `text/plain`, the
richest first. A page's other types travel in the web data, one item of UTF-8
JSON, `{"event":{type:text},"web":{web type:bytes}}` (either member left out
when empty): `event` holds what a `copy` or `cut` listener gave with
`setData`, `web` the web custom formats (`web type/subtype`) of
`navigator.clipboard.write`, one character U+0000 to U+00FF for each byte. So
a page cannot give the system's clipboard a type by its own name (the password
managers' hint, a list of files), and web data that does not read as such is
passed over. Other browsers' own containers are not read.

The Browser App's callback is
[shell/clipboard.c](../../userland/desktop/browser/shell/clipboard.c). It
answers a write from inside the callback with what `kl_window_copy_items`
returns (which offers every item the engine wrote). A read starts a paste for
each type the engine names among `text/html`, `image/png`,
`application/x-keiland-web-data` and `text/plain` that the clipboard offers,
and is answered once all their `KL_WINDOW_PASTE` inputs came, with what came;
a type that failed is left out, and with none the error is `text/plain`'s,
else the first type's. A read the view cancels, and every read of a window
that closes, lets its pastes go without an answer.

For `ASK_READ` it shows a card in the window that names the page's host and
asks to allow or block
([shell/prompt.c](../../userland/desktop/browser/shell/prompt.c)). A host too
long for the card is cut at its start, never at its end. Only the
front tab's page is asked, one question at a time. The card ignores Enter,
closes on Escape (`ECANCELED`), ignores a press or a tap until 500 ms after
the first frame with it was presented (`shell_render_card_us`), and goes when
the view cancels the question, the tab is left, the question about a page that
does not respond takes its place or the window is rebuilt or closed: those are
no answer of the person's (`EPERM`). In a low window the card leaves out its
explanation, then room around its parts, then lines of its title, so that its
buttons are in the window. Allowing starts the pastes above; a paste that
cannot be started answers its error, but `EIO` for `EACCES` and `ECANCELED`,
which would say that the person had refused or closed the question.

- **Where a paste goes**: into the focused text control or editing host; with
  neither, the clipboard is read only when the page listens for `paste`. An
  editing host takes it as one edit (one `beforeinput` and one `input`, both
  `insertFromPaste`, their `data` null in a rich host). A rich host takes
  the `text/html`, and the `text/plain` (each line a paragraph) when nothing of
  the HTML can be put in; a `plaintext-only` host, a text control and
  Ctrl+Shift+V take the text. In a rich host both input events also carry one
  read-only `DataTransfer` of the forms pasted (`dataTransfer`, the text
  alone for Ctrl+Shift+V): it is not the `paste` event's `clipboardData`, is
  not emptied after the events, and is not made when nobody listens to
  `beforeinput` or `input`. A `plaintext-only` host and a control give the
  text in `data` and no `dataTransfer`.
- **HTML pasted into a rich host**
  ([editing-paste.js](../../userland/desktop/libbrowser/bind/prelude/editing-paste.js)):
  cleaned as a read cleans it, and more strictly (`data:` URLs of links, frames
  and forms, style declarations that load a URL or bind a behavior, `style`
  elements, comments, custom elements, `is` and raw text inside a `select`
  go), then read into a document
  that runs nothing and moved into the host node by node, never written into
  its markup. Inline content goes at the caret, out of the formatting around
  it; blocks split the paragraph, its halves joining the first and the last of
  them, and in a list item or a cell they join it with line breaks. Styles that
  change nothing where they arrive are taken off again (not past 10000
  elements). HTML past 393216 characters, 10000 start tags or elements, a
  nesting 128 deep, 40000 attributes, or 256 attributes on one element is not
  pasted with its form: the plain text goes in, and nothing when there is
  none (the lengths are told before the HTML is parsed, the rest after one
  parse). Small HTML may not ask for more than a paste can do: a `style`
  attribute past 8192 characters is dropped, and where taking the blocks out
  of the inline elements around them would copy those past 3000 times, or
  write past 204800 characters of attributes, the blocks stay inside them (a
  few pages of ordinary text stay well under both).
- **What a copy puts**: a copy or a cut that no listener took over puts the
  selection's `text/plain`, and beside it its `text/html`
  ([selection-html.js](../../userland/desktop/libbrowser/bind/prelude/selection-html.js)):
  the selected nodes, inside the formatting elements, headings, lists and
  tables that shape them, with the computed color, background, font,
  underline, white space and alignment written in their `style`; event
  handlers, `nonce`, scripts, styles, comments and what is not shown (a
  shadow host's child that no slot takes, the fallback of `video`, `audio`
  and `canvas`) are left out, and relative URLs are written whole (not where
  the document's URL or base is `file:`). A
  selection that ends where the next paragraph starts ends with
  `<br class="Apple-interchange-newline">`, and a paste of it ends its line
  there. A text control copies `text/plain` alone, and a password nothing.
- **What a paste reads**: when the page listens for `paste`, `text/html`,
  `image/png`, the web data and `text/plain`; with no listener, and for
  Ctrl+Shift+V, `text/plain` alone. The `DataTransfer` has `text/plain`,
  `text/html`, the types of the web data's `event` and then the picture as a
  `File` named `image.png` (`Files` in its types). The HTML is given as it was
  read, scripts and handlers in it included: a page that puts it into its
  document filters it. A rich editing host asks for every form, listener or
  not.
- **Layers**: [view/clipboard.c](../../userland/desktop/libbrowser/view/clipboard.c)
  has the keys, the requests, the time they may take and the input held
  meanwhile; `page/clipboard.c` the focused document and its text control;
  `bind/clipboard.c` with `bind/prelude/clipboard.js` the events,
  `DataTransfer`, `navigator.clipboard`, `execCommand` and `DragEvent`.
- **A paste** reaches scripts through the `clipboardData` of that one trusted
  `paste` event, which is emptied when the dispatch ends, and through the
  `dataTransfer` of the input events of a rich editing host.
  `execCommand("paste")` does nothing.
- **Undo and redo** (`execCommand("undo")`, `("redo")`) use the history of
  the user's edits of the document's text controls and editing hosts, whatever
  has the focus, and fire `input` but no `beforeinput`. The edits of both go
  into one list, so the newest is taken back first.
- **A script reads** (`read`, `readText`) only when the document has the
  focus, the Permissions Policy feature `clipboard-read` allows its frame
  (the same origin as the top by default, or an `allow` attribute; a frame of
  another agent never reads) and the person has allowed it. No activation is
  needed. What the person answered is the top page's origin's, kept by the
  view in memory only: an allowance lasts while the tab stays on that origin,
  a block and three closed questions until the page is left or loaded again,
  after which they are asked again. Reads made while a question waits join it
  (one card): allowed, they are read one after another; closed, they are all
  refused. The question has no time limit; a read after the person's answer
  has two seconds. Leaving the page cancels what is asked or read, and a frame
  that goes cancels its own. Only the page shown is asked: a read made before
  the page is shown is refused. `navigator.permissions.query` of
  `clipboard-read` says `prompt`, `granted` or `denied` (no `change` event).
- **What a script reads**: `readText` the `text/plain` (empty for an empty
  clipboard). `read` gives one `ClipboardItem`: the web custom formats of the
  web data, then `text/plain`, `text/html` and `image/png`, each a Blob of its
  type (an empty clipboard: an item with no type); the web data's `event` is
  not given. The HTML is cleaned of what could run (scripts and the elements
  that load things, `on*` attributes, `javascript:` URLs, `iframe` `srcdoc`,
  SVG animations of a link's URL, raw-text elements inside `math` or `svg`
  that hold `<`, comments inside `math` or `svg`; a form leaves its contents),
  with no style inlining, unless `unsanitized: ['text/html']` asks for it as
  it was written. What is cleaned is parsed again, as a page's own parse
  would, and cleaned again until it stays the same (empty when it does not
  after eight times).
- **A script writes** (`write`, `writeText`, `execCommand("copy")` and
  `"cut"`) only with the person's activation and the focus, and not from a
  frame of another origin's agent or a sandboxed opaque one. `write` takes one
  `ClipboardItem` of `text/plain`, `text/html`, `image/png`, `image/svg+xml`
  and web custom formats; it looks at the permission when it is called, and
  writes once all the values are there (a Blob has to be of its type and a PNG
  has to decode; its bytes are written as they are). A document that is not
  in a secure context has no `ClipboardItem` and no `navigator.clipboard`.
- **The title bar's field keeps the window's menu.** While a field of the
  window's title bar is edited (the location), a Cut, Copy or Paste of the
  window's menu (or of its shortcut) is not sent to the window: its program
  would give it to the page, whose script could read what was meant for the
  field. zedBSD's compositor does this
  ([menu-shell.c](../../userland/desktop/wayland/menu-shell.c)) and carries the
  choice out in the field; libkeiland on Windows keeps it from the window too,
  and nothing happens in the field there.
- **Only the document with the focus** hears of a copy, a cut or a paste; its
  parents and its other frames learn nothing, not even that there was one. A
  paste whose document lost the focus before the answer is dropped.
- **A password field** gives its text to nobody: neither the events nor the
  requests happen.
- **Nothing waits in place.** While a read, or the write of a cut, is under
  way, the person's later input is held and carried out after the answer in
  its order, each as when it was made: a key typed for one origin's document
  does not reach another's, and a press on something that has moved away goes
  nowhere. All that is held shares one wait of two seconds, after which the
  paste is given up. A cut leaves its field only once the program has it.
- **Limits**: 16 MiB for each form, whole or not at all (a `copy` leaves a
  longer one out, and writes nothing when that is its text; `write` and
  `writeText` are refused, a read with one is `EFBIG`); 1024 inputs held.
- What is copied or pasted, and how long it is, is never written to a log, a
  trace or the statistics.

#### Formatting in the browser engine

- **The keys.** In a rich editing host, Ctrl+B, Ctrl+I and Ctrl+U (the Latin
  letter at the key's place, without Shift) put bold, italic and underline on
  what is selected, with `beforeinput` and `input` of `formatBold`,
  `formatItalic` and `formatUnderline`. A host of plain text, a `<textarea>`
  and an `<input>` are left alone. At a caret the key changes nothing in the
  DOM: the format is held for what is typed next.
- **The held format.** It goes on the text typed next, an input method's
  composition from its first character, and follows the caret onto a new
  line. Text that is deleted, cut or typed over holds the format of its first
  shown character (bold, italic, underline, strike-through; no color, class or
  link). It is forgotten when anything else moves or sets the selection, and by
  the next edit that does not carry it on.
- **On or off.** The format is taken off when all the selected text already
  shows it, and put on otherwise; the elements are those of Chromium (`<b>`,
  `<i>`, `<u>`, `<strike>`), and a style that makes text bold or italic from a
  block is countered by a `<span>` that says `normal`.
- **One edit, one step.** The DOM is changed only by the three recorded
  functions (`put`, `pull`, `write`); an element whose attributes would change
  is replaced by a changed copy, so that one undo takes one formatting back.
- **For scripts.** `execCommand` of `bold`, `italic`, `underline`,
  `strikeThrough`, `insertParagraph` and `insertLineBreak` fires no
  `beforeinput`, only `input`, and that only when the DOM changed.
  `queryCommandState` answers for all of the selected text (`queryCommandIndeterm`
  says that only a part has the format); at a caret it answers with the held
  format, or with the one around the caret.
- **Where.** `bind/prelude/editing-format.js` holds the edit, the held format
  and what the queries ask; `page/editing.c` turns the keys into it.

#### The clipboard in the title bar's field

A title bar's text field (a search field, a breadcrumb's path such as the
browser's address) is the compositor's own, so the compositor copies, cuts and
pastes in it itself
([titlebar-shell.c](../../userland/desktop/wayland/titlebar-shell.c),
[clipboard.c](../../userland/desktop/wayland/clipboard.c)); no window and no
protocol is involved.

- **Keys**: Ctrl+C or Ctrl+Insert copy, Ctrl+X or Shift+Delete cut, Ctrl+V or
  Shift+Insert paste, once per hold. Ctrl+Z is taken and does nothing (the
  window would undo its page). Copy and cut need a selection.
- **Keyboard, history and menu**: while the field has the keyboard, the
  on-screen keyboard's Copy, Cut, Paste and Select All act on the field, an item
  pasted from the clipboard's history goes into it, and so do the Cut, Copy and
  Paste of the window's menu; nothing of these reaches the window. The other
  tools (Undo, Redo and the selection's start and end) are faint and do nothing.
- **Copy and cut** put the text first in the clipboard's history and make it the
  compositor's own selection, offered to every window as `text/plain`; it
  stays when the field or its window closes. A cut removes the text only once
  it is on the clipboard.
- **A paste uses the text where it already is**: the compositor's own
  selection, or the history's newest item when that is the selection a client
  holds. Otherwise (a secret selection, or one the history has
  not read to the end) it reads the source through a pipe of its own, without
  stopping the compositor, for at most two seconds and 64 KiB. A secret text is
  never kept in the history and is wiped after use; the field wipes its text
  when its editing ends.
- **While a paste waits**, what is typed comes after the pasted text, Enter
  submits once the text is in, and a second paste is ignored. A new selection,
  the source going before it has written the text, the field's end, or the
  keyboard leaving it (another window, the lock screen, App Home) gives the
  paste up.
- **One line**: the text is made to fit the field
  ([field-text.c](../../userland/desktop/wayland/field-text.c)): broken UTF-8
  and control characters are left out, leading and trailing white space and line
  breaks go, a text wrapped only by line breaks joins up, and one with words on
  lines gets a space for each break.
- **Limit**: the field holds 8191 bytes, and 1023 for a window whose
  libkeiland speaks the titlebar protocol below version 8; its labels, tab
  titles and suggestion labels stay at 1023. A paste, an input method's commit
  or a typed character that would make it longer is not cut; it changes
  nothing. An input method is told at most 4000 bytes around the cursor, and a
  client that does not read its events misses the field's changes in between,
  not the text at the end of the editing.
- **Lock**: the lock screen empties the history but keeps the compositor's own
  selection while it is the selection, as an application's selection stays over
  a lock; a text the compositor no longer offers is wiped. Log Out wipes it.
  While the screen is locked the compositor gives no client the clipboard or
  the primary selection, whoever holds them (a drag's data still goes where it
  is dropped). No paste happens while the lock screen, the login screen or App
  Home takes the keys.
- **A reader that closes early**: when the program that receives the
  compositor's text closes its pipe before reading it all, only that write
  ends and the compositor goes on. At start the compositor gives SIGPIPE a
  handler that does nothing, so the write fails with EPIPE; it does not ignore
  the signal, which the programs it starts would inherit, and leaves a signal
  already ignored as it is.
- **Log**: the lines name the operation, never the text; its length only with
  the typed-text diagnostic (see *Typed text in logs*).

#### Selecting with the pointer

A press and a drag of the main button select the page's text, as a mousedown's
default action; canceling `mousedown`, `pointerdown` or `selectstart` stops
it, canceling `mousemove` does not.

- **Layers**: [page/selecting.c](../../userland/desktop/libbrowser/page/selecting.c)
  decides where a selection may begin, keeps the press and follows the drag;
  `bind/prelude/selection-pointer.js` fires `selectstart` and applies the
  places to the `Selection` (so `selectionchange`, the painting and the focus
  rules are those of any selection); `layout/caret.c` finds the boundary point
  under a point of the page.
- **Where nothing begins**, the existing selection is kept: on a link, a
  draggable element, an image, a canvas, a video, a control, an iframe's frame,
  and on text whose own computed `user-select` is `none` outside an editing
  host. A press on a text field empties the document's selection; the field
  has its own. An editing host whose focus the page's listeners took away gets
  no caret.
- **The point**: a transform is undone; the lines of what the point is on are
  looked at first, then those of what holds it, then the whole document. A
  point above a line goes to its start and one below it to its end. A drag
  outside the view is taken to the view's edge.
- **Scrolling while dragging**: a drag held in the belt at an edge (20px
  inside it, a quarter of a small box), or beyond the edge, scrolls about
  every 16ms by as many pixels as the pointer is past the belt's inner edge,
  and the selection reaches the text now under the pointer. The innermost
  scroller around the press (an element the person may scroll, then a frame's
  page) that can move that way and that the pointer is past moves first, then
  the ones around it, the page last; an axis whose overflow is hidden does not
  move, and the page scrolls only up and down. A press near an edge that has
  not moved, or one waiting inside the selection, scrolls nothing. It stops at
  the release, when the pointer leaves the belts, when nothing can move, or
  when the page changes or empties the selection. The page hears `scroll` and
  `scrollend` as for the person's scroll. A frame of another agent scrolls
  only its own page.
- **Boundaries**: a selection stays in the document it began in. One that began
  in an editing host ends at the host's edge; one that began outside stops
  before or after a host or a shadow host it would end in; one that began in a
  shadow tree stays in that tree, and a drag that leaves it stops at the
  tree's (or the edited host's) start or end. An island (an
  element not edited inside the edited content, as a chip or a mention) is
  taken whole or not at all: a drag from the content stops before or after it,
  and one that began in it stops at its start or end.
- **A press inside the selection** waits: a release without moving empties it,
  or puts the caret there in an editing host, and a move from it of the mouse's
  main button alone, without Shift, drags the selected text out of the window
  when the program takes it (the `drag_start` or else the `drag_text` callback
  of [browser.h](../../include/libc/browser/browser.h); the Browser App takes
  `drag_start` and offers the text, the HTML and the picture of the data,
  with its own `application/x-keiland-web-data` always among the types (empty
  when the page has none), and the operations the source allows). Its forms are
  those a copy gives, with no `copy` event and the clipboard left alone, and
  the selection stays. A finger, a selection the page changed or emptied since
  the press, or a program without the callback begins a new selection instead.
  A click handler that selects something else keeps what it selected.
- **Dragging an element**: for a program with `drag_start`, the main button
  moved past the same 4 px from a press on an element with `draggable="true"`
  (the first one outward from the node pressed; `draggable="false"` is passed
  over) fires `dragstart` there, gives up the press with `pointercancel` and
  gives the program the data and the operations `effectAllowed` allows, with
  no data too and without a picture. A link with no attribute on the way
  starts nothing of the page's, a field, a list box or a slider keeps its
  press, and a selection under the press is dragged instead. A press
  given up for a drag is the page's no more, whether or not the program took
  the drag: moves come with no button held, and the release fires nothing and
  clicks nothing. An element in a frame of another agent is not dragged.
- **Dragging an image**: an `<img>` that shows a picture is dragged by the
  same path as a draggable element (`page_drag_press` in `page/drag.c`), and
  the innermost such thing outward from the node pressed is the source: an
  image in a link or in a draggable element is dragged itself, and an image
  with `draggable="false"` is passed over. `dragstart` is fired at the image,
  and canceling it leaves an ordinary press whose moves and click reach the
  page. The data starts with the image's absolute URL as `text/uri-list`, kept
  in the web data, and with no `text/plain`. The program's `drag_start` is also
  given the picture (`browser_drag.picture`, the pointer at its middle); the
  Browser App offers it as `image/png`, encoded after the drag started, and the
  URL as the text when the data has none. An image with no picture to show, an
  image in a frame, an inline svg, a canvas, a video and what lies over an
  image drag nothing. A press inside a selection that has text drags the
  selection instead; a selection of images alone has none, and the image is
  dragged. A press whose `pointerdown` or `mousedown` the page canceled drags
  no image either: a map or a slider that pans its pictures keeps the moves. A
  program with `drag_text` alone does not drag images;
  `browser_view_request_image` and `browser_view_image_at` still give the image
  at a place.
- **A drop of the dragged selection** over the same tab's page goes into an
  input of a text type, a text area or an editing host (a plain-text one takes
  the plain text), at the point under the pointer and never inside the dragged
  selection; the editing is a paste's, told as `insertFromDrop`, and it
  focuses its target and selects what it put there. Text dragged from an
  editing host moves (`deleteByDrag` first) unless Ctrl is held at the drop,
  when it is copied; other text is copied. The program brings the drag back
  to the view with `browser_view_drag_over`, `_leave`, `_drop` and `_end`,
  and hears what a drop would do from the `drag_answer` callback. The program
  answers the system with the page's own action (a link as a copy) and tells
  the page the action its drag ended with. The window hears a drag of any type
  (`KL_DROP_ANY`). One from another program, another window or another tab is
  told to the page with the names of its types (`browser_view_drag_offer`),
  and with its text, HTML, URLs and web data once it was dropped; its source is
  told of a copy, whatever the page answers. Files dropped are given to the page
  as `File` objects once the engine has read them (`browser_drop.files`,
  `page/file.c`); the page never sees their paths. A picture alone is refused.
  Files and web URLs dropped where the page takes nothing open in new tabs, ten
  at most; a file: URL a page dragged is not opened.
  The page's own drags fire `dragstart`, `drag`, `dragenter`,
  `dragover`, `dragleave`, `drop` and `dragend`; `page/drag.c` has the order,
  and `bind/clipboard.c` the data, which only `dragstart` and `drop` can read.
- **Units**: a second press of the mouse selects the word at the point and a
  third the paragraph, at once even inside the selection; a drag then extends
  by the same unit and what it started with stays selected. A press with shift
  extends from where the selection started (the unit of the press or drag that
  made it, else its anchor, as a caret); where it focuses an editing host, the
  focus does not put the caret at the host's start, so the start is not lost.
  Text of `user-select: all`, outside
  the editing hosts, is taken whole by a press on it and by a drag or a press
  with shift that reaches into it.
  The words are those of `Selection.modify` and the keys that move by words
  ([selection-modify.js](../../userland/desktop/libbrowser/bind/prelude/selection-modify.js)):
  letters and digits (marks apart from them), Japanese by kind of character,
  other marks one at a time, white space as a run. A word also stops at a
  drawn image, field (`select` and `textarea` too), `iframe`, `object`,
  `audio`, `meter` or `progress`, and at a button's edge. A paragraph is a
  block's text, cut at `<br>`, the line breaks of pre-formatted text and a
  drawn block in the flow, even one without text (`hr`); the selection
  ends at its last character, without the line break after it. Right of a
  line's end a second press takes the last word. A finger's tap counts one
  press.
- **A press that asks for a menu** (the secondary button's, or a finger's long
  press told as a tap with it) moves the focus and places the caret as a press
  of the main button does, unless `mousedown` was canceled; inside the
  selection (the document's or a field's) it keeps it, a finger elsewhere takes
  the word, and nothing is dragged after it. Then `contextmenu` fires, and
  unless the page canceled it the program hears the `context_menu` callback of
  [browser.h](../../include/libc/browser/browser.h) with the view's point of the
  press and what can be done now (copy, cut, paste, select all). A frame of
  another agent tells the view, which calls it. The program gives what the
  person chooses to the page as Control with C, X, V or A, so the page's events
  and the clipboard's permissions are those of the keys.
  The Browser App's menu is Cut, Copy, Paste and, below a separator, Select
  All, over the tab in front, with what cannot be done now greyed. A menu takes
  the pointer, so the release of a right button still held never comes; the
  program gives that press up without a click.
- **Shadow trees**: a document has one selection, whose two ends are always in
  one tree of it (the document's or a shadow tree's), so pointer, keys, IME,
  copy and painting work in a shadow tree as in the document. What a script
  sees depends on the tree it asks: `document.getSelection()` shows a selection
  in a shadow tree as collapsed before the shadow host (its `type` and
  `toString()` are those of the selection; a node or place of a shadow tree is
  never given, a script's own included); `shadowRoot.getSelection()` shows the
  selection in its tree and in the shadow trees inside it (retargeted there),
  and nothing outside it; `getComposedRanges({shadowRoots})` gives the ends in
  the roots named, the others moved to their hosts. `InputEvent.getTargetRanges()`
  gives its range only during the dispatch and only to a listener that may see
  where the range starts.
- **Cost**: without a press held, a move adds no work; a view on its own
  threads merges the moves that wait, so a drag changes the selection once for
  them. The rectangles of selected text are looked for only in the lines that
  hold each text; the lines of every text are found once for each layout, with
  the index of its boxes.

### Typed text in logs

The lines the programs write go into the session's log, which every program of
the same user can read, and a program cannot always tell a secret from other
text (a password asked at the far end of a connection). So by default no
program writes what the user typed into a log: a field's or an input method's
text, a preedit or a reading, a search, the text copied out of a document, a
name typed into a name field, the title of a tab or a notification. The line
keeps its form and says the text by its length in bytes, as `<6>`
([typed-log.h](../../userland/desktop/typed-log.h)). The paths and names of
files already on the disk are written as they are, and so are the addresses
and name servers typed for the wired network, the SSID of a Wi-Fi network and
a user's name, which are no secret.

What tells the text in another way is left out as well:

- which key was pressed (its code, row, column or index), in the compositor's
  and the on-screen keyboard's lines, with `--log-frames` too, and in the PDF
  viewer's and the image viewer's;
- where on the on-screen keyboard a finger, a pen or the pointer was (the
  place tells the key), with `--log-frames` too;
- the code point of a glyph the compositor draws into its atlas;
- the length and the checksum of what is copied, pasted, selected or dragged,
  in every program;
- what follows the opcode in the X server's dump of a client's held request.

`KL_LOG_TEXT=1` in the environment is the diagnostic interface that writes all
of these. With it the log tells what was typed, so it is removed when the
diagnosis is done. A field known to be a secret is written by no line, with
this set too: neither its text nor its length (the PDF viewer's password card
writes no line for its keys). The PIN of the security key dialog is such a
field, and no line names the site or the accounts of a request. The compositor says once at its start whether the
texts are written.

The browser's window follows the same switch (`userland/desktop/browser/shell/log.c`):
by default a title, typed text and a window's name are said by their lengths, an
http or https address by its scheme, host and the length of its path (the path
itself may be a secret link), a file or about address by its path too, with the
user information, query and fragment by their lengths, another scheme by the
scheme alone, a page's console line by its kind of error, the host and line it
was made at and its length, and a page that does not load by its origin. A window
driven by a script of input (`BROWSER_AUTOPILOT`) writes them whole, as the
script's texts are not the user's; the headless modes' messages are the program's
output and are written whole.

## libkeiland-backend: the operating-system boundary

Existing Wayland compositors are tightly bound to Linux interfaces (DRM/KMS,
dma-buf, logind, udev). Porting one to another POSIX system usually means
forking it. Keiland instead puts every operating-system dependency of the
compositor into a backend, `libkeiland-backend`, with one interface
([keiland-backend.h](../../userland/desktop/wayland/backend/keiland-backend.h))
and one implementation per system:

- zedBSD: [userland/desktop/wayland/backend/zedbsd/](../../userland/desktop/wayland/backend/zedbsd/), linked into the compositor by the zedBSD build
- Linux: [apps/keiland/linux/backend/](../../apps/keiland/linux/backend/), built by `apps/keiland/linux/Makefile`
- FreeBSD: [apps/keiland/freebsd/backend/](../../apps/keiland/freebsd/backend/), built by `apps/keiland/freebsd/Makefile`

The interface and the parts zedBSD shares with the other systems (the machine,
media and print areas, peer credentials, and the `ENOTSUP` answers zedBSD
needs) are in `userland/desktop/wayland/backend/`, beside the zedBSD
implementation. The parts only Linux and FreeBSD use (the DRM display, evdev
input, dma-buf GPU buffers, the wpa_supplicant client, the audio pump, the
session-less seat and their `ENOTSUP` answers) are kept in each of
`apps/keiland/linux/backend/` and `apps/keiland/freebsd/backend/`: each system
has its own copy, so a fix to one is made in both, and the two copies are kept
in step. The backend's directory is inside the compositor's; operating-system
code belongs under `backend/`. The compositor reads no operating system's
kernel header and no system-specific Vulkan extension, so its source is the
same on all three systems. The GPU wire module (`gpu-host.c`) lends the
compositor's objects to the backend, and the overlay plane (`overlay.c`) and
the power strategy (`power-menu.c`) call the backend's
`kl_backend_gpu_overlay_*` and `kl_backend_power_strategy_*`. zedBSD
implements them in `backend/zedbsd/overlay-zedbsd.c` (zedBSD's overlay
extension of Vulkan and the kernel's GPU descriptor) and `power-zedbsd.c`
(the kernel's thermal strategy); Linux and FreeBSD answer `ENOTSUP` or that
there is no overlay, so every video is composed and the Power Mode page offers
no choice of mode. On Linux and FreeBSD the network display and the RDP headless
session cannot start either: libmedia's video encoder is not built there, and
`compat/media-encoder-none.c` answers `ENOTSUP` to creating one. The Linux and FreeBSD builds are under `apps/` because they build
the desktop for another operating system; each package's `Makefile.linux` and
`Makefile.freebsd` stays beside its sources, and the two Makefiles under
`apps/` list them. Linux builds with `make -C apps/keiland/linux`, FreeBSD with
`gmake -C apps/keiland/freebsd` (GNU make is required there).

The compositor calls only this interface; an area a system does not offer
answers `ENOTSUP`. Applications never see the backend.

GPU buffers show why the split matters. On Linux, buffers are shared through
dma-buf. On zedBSD, the GPU driver offers a much simpler buffer model, and the
compositor uses that directly. With both behind the backend, the same
compositor is a complete, maintainable desktop on Linux and on a non-Linux
POSIX system such as FreeBSD, not a Linux program with a compatibility layer.

The backend covers every area where the systems differ: the network, sound,
power, the seat and session, input devices, the display, shared memory and the GPU buffers.

## Where libkeiland runs

An application calls the same libkeiland API in every place it runs, but what
libkeiland does with a call depends on what is on the other side. There are
three cases. They differ in one question: does the compositor (or the system)
speak Keiland's own Wayland extensions?

Linux appears twice, because the question has two answers there. On a Linux
desktop that runs Keiland's own compositor, libkeiland is case 2. On a Linux
desktop that runs any other Wayland compositor (weston, GNOME, KDE, Sway), it
is case 3.

| | Where | What carries the display | What carries sound, Wi-Fi, Bluetooth, the phone and the rest | Status |
| --- | --- | --- | --- | --- |
| 1 | zedBSD | Wayland: the Keiland compositor | The compositor, through Keiland's extensions | Built |
| 2 | The Linux and FreeBSD builds of Keiland's compositor | Wayland: the Keiland compositor | The compositor, through the same extensions | Built |
| 3 | An ordinary Wayland compositor on Linux, or another operating system (Windows, Android) | An ordinary Wayland window, or the system's own window | The operating system's own API where the layer has one; otherwise a stub that answers "not supported" | Built for Windows, Android and ordinary Wayland on Linux; sound works only on Linux |

### 1. On zedBSD

Only the display is plain Wayland (core Wayland and `xdg-shell`). Everything
else an application can reach is owned by the compositor, which is the one
program that talks to the system's services, and libkeiland asks it through
Keiland's extensions:

| Extension | What libkeiland uses it for |
| --- | --- |
| `kl_system_manager_v1` | The entry point of the system calls. Its `get_*` requests make one object per area: `kl_system_settings_v1` (the desktop's settings), `kl_system_network_v1` (Wi-Fi, links, DNS), `kl_system_audio_v1` (output devices, volume, mute), `kl_system_power_v1`, `kl_system_devices_v1` (removable media), `kl_system_bluetooth_v1`, `kl_system_phone_v1` (messages and calls through a paired phone), `kl_system_printers_v1`, `kl_system_displays_v1`, `kl_system_notify_v1`, `kl_system_mail_v1`, `kl_system_account_v1`, `kl_system_machine_v1`, `kl_system_monitor_v1` and others. When a client binds the manager, the compositor sends a `capabilities` event telling which areas this system has (`KL_SYSTEM_HAS_*` in `<keiland/keiland_system.h>`) |
| `kl_audio_v1` | Audio streams. The compositor makes a ring in shared memory for each stream; the application writes sound into it and the sound never passes through the compositor's messages |
| `kl_gpu_buffer_v1` | Sharing GPU buffers with the compositor (see below) |
| `kl_titlebar_v1`, `kl_theme_v1`, `kl_glass_v1`, `kl_edit_v1`, `kl_keyboard_inset_v1`, `kl_ime_status_v1` | The window UI described in [Wayland compositor and protocols](#wayland-compositor-and-protocols) |
| `kl_game_v1` | The game mode: the compositor lends a full-screen surface its display images and the program's Vulkan presents into them. Only libvulkan's Wayland surface speaks it |

The wire of each extension is a header shared by the compositor and libkeiland
(for example `userland/desktop/libkeiland/system/kl-system-protocol.h` and
`userland/desktop/libkeiland/audio/kl-audio-protocol.h`); neither side includes
the other's code, and an application includes neither.

zedBSD's Wayland is its own implementation (`userland/desktop/libwayland/`). It
has no DRM/KMS and no dma-buf. A client shares a GPU buffer by giving the
compositor a descriptor that the kernel's GPU driver understands, through
`kl_gpu_buffer_v1`, instead of through `zwp_linux_dmabuf_v1`. The same
extension carries the fence a surface's next commit waits for, the alpha mode
of a buffer and the capabilities of the compositor's overlay plane. This is
the one place where the zedBSD compositor's graphics path is not shared with
an ordinary Wayland compositor.

The security keys (`kl_security_key_*`, `<keiland/keiland_security_key.h>`) go
through the compositor too, with `kl_security_key_manager_v1`. An application
asks for a WebAuthn sign-in or registration, naming its window, and gets only
the result. The compositor shows its own dialog, takes the PIN, lists the
accounts and speaks CTAP2 and U2F to the key with libpasskey on threads of its
own ([wayland/backend/security-key/](../../userland/desktop/wayland/backend/security-key/)),
so the PIN and the accounts' names never reach an application. A program whose
dialog ended without success is shown another only after the person has pressed
or typed in its window (its title bar and tabs and the on-screen keyboard
included). The PIN's page is locked in memory; where that is refused, as at the
limit of locked memory, the dialog goes on all the same, because a sign-in that
cannot be done costs more and the PIN is zeroed right after its use. The global
is not offered on the login screen, by a headless compositor or to another
user's program. Where the system has no keys to offer,
`kl_security_key_capabilities` answers 0. The limits of this are in
[Security](security.md#security-keys-for-applications).

The dialog shows what to do largest, with a picture of the key and the hand
where there is one. Who asks (the compositor's mark, the site, the origin, the
application and any warning) comes before it: in a column on the left with the
buttons under it on a wide screen, above it on a tall one. The shape follows the
screen's aspect ratio: a square or wider screen has two columns, a taller one
has one, and a screen keeps the shape it has until the other side is a tenth
longer. A low screen packs the two columns closer. The card, the site and the
buttons do not move while the dialog changes between the PIN, the touch, the
insertion and the check. The mark, the site, the origin, the application and
the warning are never left out; where the screen is too small, the key's model,
the heading, the account's name, the top page and the line of explanation are.
In two columns the site takes two lines, and the page two or (in a low card)
three, before their left is cut, so that the end that names their owner stays.
The site's second line starts after a '.' where that fills at least half of it.
Where the left column would not keep the top page, the page and then the site
give up their extra lines first. A request long enough to
say that its time is nearly over keeps the line for it from the start, and an
account or a button that moves for any reason while its state is on screen takes
no press until it has been seen there for 500 ms. So does another list of
accounts under the same state.
When the screen's size, scale or turning changes, what is held is let go, the
card is laid out again and no press is taken until the new places have been on
screen for 500 ms; the keyboard, the typed PIN and the request go on.  The
administrator permission dialog lets go of its buttons the same way.

### 2. On Keiland's compositor for Linux and FreeBSD

The Linux and FreeBSD builds ([apps/keiland/linux](../../apps/keiland/linux/),
[apps/keiland/freebsd](../../apps/keiland/freebsd/)) are the same compositor
with a different [libkeiland-backend](#libkeiland-backend-the-operating-system-boundary).
The compositor, not the application, owns the device support: the backend turns
the system calls into that system's own mechanisms. So libkeiland runs there
unchanged, with the same extensions as on zedBSD: the same
`kl_system_manager_v1`, `kl_audio_v1`, `kl_titlebar_v1` and the others. The
backend answers `ENOTSUP` for an area the system does not offer, and the
compositor's `capabilities` event tells the application.

The one difference is the GPU buffer. The backend names the compositor's
buffer global (`kl_backend_gpu_global_interface()`): it is `kl_gpu_buffer_v1`
on zedBSD and `zwp_linux_dmabuf_v1` (the standard Linux dma-buf protocol)
on Linux and FreeBSD, where the GPU driver has dma-buf.

### 3. On an ordinary Wayland compositor, and on other operating systems

Here there is no Keiland compositor, so none of the `kl_*` extensions exists
and libkeiland cannot ask anyone to open a menu, play a sound or join a
Wi-Fi network for it. libkeiland is built with a platform layer instead,
which gives the window and the input from the system and fills in the rest:

- **The display and input** are the system's own: a Win32 window, an Android
  Activity, or an ordinary Wayland window (`xdg-shell`, `wl_shm`, and the
  standard clipboard, text input and tablet protocols). The widgets, the
  touch motion, the scroller and the gestures are libkeiland's own code and
  are the same everywhere. The Wayland layer reuses libkeiland's own Wayland
  client files unchanged; Windows and Android replace them.
- **Sound** goes through the operating system's own API where the layer has
  one. The Linux layer plays the streams itself (see below and
  [Audio, section 6.3](audio.md#63-libkeiland-without-a-keiland-compositor));
  the Windows and Android layers do not have it yet, and their audio calls
  are stubs.
- **Security keys** are served by Keiland's compositor or by the system. The
  Linux layer has libkeiland's client of `kl_security_key_manager_v1`, which an
  ordinary Wayland compositor does not offer, so
  `kl_security_key_capabilities` answers 0 there. The Windows layer has
  Windows' own dialog carry the operation out (`webauthn.dll`, Windows 10
  version 1903 and later), which also offers Windows Hello and a phone
  (`KL_SECURITY_KEY_PLATFORM`); without the library the capabilities are 0. The
  program sees no PIN and no list of accounts there either. It calls the
  library from a worker thread, one call at a time in a process, and ends the
  operation in `kl_app_dispatch`; after a dialog that may have shown ended
  without success, it refuses the next one until the person has used the
  window, and it refuses an operation whose window is not in front, without
  waiting for it to come there as the compositor does
  (rules for an honest program's pages, not a protection against a program
  that calls the library itself). A sign-in's answer does not tell how the
  authenticator was reached. The Android layer answers "not supported" and
  reports no capabilities.
- **Every other device area** (Bluetooth, Wi-Fi control, the phone, printers
  and so on) is answered "not supported". For each function of the public
  headers that the layer does not implement, `unsupported.c` has a stub: a
  function that returns `int` returns `ENOTSUP`, one that returns a pointer
  returns `NULL`, any other value returns 0, and a `void` function does
  nothing. The Windows and Linux layers' `unsupported.c` is generated from
  the public headers and not edited by hand, so every function of the API has a
  definition; the Android layer's is made from the Windows one. The
  Keiland-only window features that a layer does not implement (application
  menus, glass, the keyboard inset and the settings) and every `kl_system_*`
  call are among them. The title bar is not among them: each layer provides its
  own.

The layers that exist are in [apps/libkeiland](../../apps/libkeiland/README.md):
`win32/` (used by the Windows terminal and browser), `android/` (used by the
Android terminal and the Android display sink) and `linux/` (used by the
Browser App's Linux build, [apps/browser/linux](../../apps/browser/linux/README.md),
which runs the browser on a development machine). An application is therefore
written once against the API; what it can do on a given system is what that
system's layer implements, and a program that uses a device area checks the
result of the call (or the capabilities where they exist) instead of assuming it.

The Linux layer differs from the other two in that it keeps libkeiland's own
window code and adds to it. Where the compositor frames no window, it draws the
title bar as a sub-surface above the window, with the controls a program
declares and the window's buttons, moves the window by a drag on the bar, and
resizes it from a shadow round a floating window; where the compositor frames
the window, the bar holds the program's controls alone. It does not show tabs.
Its appearance comes from the environment (`KEILAND_APPEARANCE`,
`KEILAND_ACCENT`) and is not watched, and its sound is the process's own
(`KEILAND_AUDIO` chooses where it goes).

#### Sharing GPU buffers on Linux

A program that draws with Vulkan reaches the compositor through
`libvulkan-compat`, which wraps the host's Vulkan loader and gives it a Wayland
surface. It can present in two ways, and chooses between them when the
swapchain is made:

- **DMA-BUF**: the swapchain's images are exported and handed to the compositor
  through `zwp_linux_dmabuf_v1` (version 3), so that the compositor uses the
  GPU's memory without a copy. This is the path of a hardware GPU.
- **`wl_shm`**: nothing is exported. The program renders into ordinary Vulkan
  images, waits for the work to finish, reads the frame back into host memory
  and copies it row by row into a `wl_shm` buffer. It is slower, but it works
  wherever a compositor can read shared memory. Its surface formats are the two blue-first 8-bit formats
  (`B8G8R8A8_UNORM` and `_SRGB`).

The choice is automatic. `wl_shm` is used when the Vulkan device is a CPU
device (a software renderer such as lavapipe, whose memory a compositor has
nothing to gain from, and some compositors cannot read such a DMA-BUF at all),
and when the compositor does not offer `zwp_linux_dmabuf_v1` (for example weston
on an X11 backend). Otherwise the DMA-BUF path is used. A compositor that
offers neither global leaves the program without a swapchain. For a test, the
environment variable `LIBVULKAN_COMPAT_WSI` can force the choice: `shm` or
`dmabuf`; any other value is ignored. The same library is used by Keiland's
compositor builds for Linux and FreeBSD, where the compositor offers
`zwp_linux_dmabuf_v1` and a hardware GPU keeps to the DMA-BUF path.

## Text of other scripts

The desktop's sans-serif font (Mahora) has the letters of Latin-1 but for a
few, and its next companion, which has the others, is monospaced. A Latin,
Greek or Cyrillic letter that only the companion has is therefore drawn with
Noto Sans (`keiland-latin.ttf`), so that Polish, Czech, Turkish or Russian text
is spaced as proportional text is (libtruetype `truetype_script_letter`; the
browser, libkeiland's text, the text editor and the compositor's titlebar look
there first). Without that font the companion draws them. The monospaced font
keeps its companion's letters, which are as wide as its own.

Armenian, Georgian (Mkhedruli, Mtavruli, Asomtavruli and Nuskhuri), Ethiopic,
Lao and Thaana are drawn with the desktop's Noto Sans of each
(`keiland-armenian.ttf`, `keiland-georgian.ttf`, `keiland-ethiopic.ttf`,
`keiland-lao.ttf`, `keiland-thaana.ttf`), looked in after every other font by
libtruetype's script table. None of them is shaped and GPOS is not read: a
mark stands where its glyph's outline puts it, and the Lao font stays at 2.002,
whose marks are drawn so. The exception is a Thai or Lao tone mark over a vowel
mark, or before the vowel am (U+0E33, U+0EB3) whose ring is under it: the
browser and libkeiland's text raise it until it is clear of its script's long i
(libtruetype `truetype_tone_raised`; libbrowser `text/shape.c`, `text/font.c`;
libkeiland `ui/text.c`). The terminal, the text editor and the compositor's
titlebar draw the two over each other.
Thaana runs from the right; in the browser its vowel marks stand at their
consonant's left edge as the Arabic ones do (libbrowser `paint/list.c`).

Cham, Batak, Tai Viet, Tai Le, Vai, Linear A, Tagbanwa, Lepcha, Inscriptional
Pahlavi, Balinese and the Egyptian hieroglyphs have a Noto Sans each too
(`keiland-cham.ttf`, `keiland-batak.ttf`, `keiland-tai-viet.ttf`,
`keiland-tai-le.ttf`, `keiland-vai.ttf`, `keiland-linear-a.ttf`,
`keiland-tagbanwa.ttf`, `keiland-lepcha.ttf`, `keiland-pahlavi.ttf`,
`keiland-balinese.ttf`, `keiland-egyptian.ttf`), for the single characters
pages take from them as ornaments. Text written in these scripts is not shaped:
its characters stand one after the other, a vowel sign drawn before its
consonant too, and the hieroglyphs are not put together in groups.

## Text of Indic and Arabic scripts

Devanagari, Bengali, Gurmukhi, Gujarati, Oriya, Tamil, Telugu, Malayalam and
Sinhala text is drawn with the desktop's Noto Sans of each
(`keiland-devanagari.ttf`, `keiland-bengali.ttf`, `keiland-gurmukhi.ttf`,
`keiland-gujarati.ttf`, `keiland-oriya.ttf`, `keiland-tamil.ttf`,
`keiland-telugu.ttf`, `keiland-malayalam.ttf`, `keiland-sinhala.ttf`, looked in
after every other font, by libtruetype's script table). The desktop does not
shape: only the order of the vowel signs written after their consonant and drawn
before it is changed, by one table in libtruetype (`indic.c`,
`truetype_indic_order`). A sign drawn on both sides of its consonant (U+09CB,
U+0BCA, U+0D4A and the like) is drawn as its two parts, or three for U+0DDD;
`truetype_indic_extra` tells how many glyphs more that is, for a caller's
arrays. The sign goes right before the consonant before it (and its nukta), so a
conjunct keeps its virama (hasanta, halant) visible and drawn as separate
letters. There is no reph, no half form, no ya-phala or ra-phala and no dotted
circle. A Telugu vowel sign over a consonant that has a headstroke lies over it,
and a Telugu or Kannada conjunct's letters run into each other. Kannada and the
scripts of other countries are drawn in the order written. A mark stands where
its glyph's own outline puts it (GPOS is not read), so the Bengali and Sinhala
fonts stay 2.x releases, whose marks are drawn that way. Every release of the
Oriya font leaves its marks right of their origins; libtruetype moves those back
over their consonant by a fixed distance for each (`design.c`,
`truetype_marks_find`), which is right for a consonant of the common width and a
little off for a wide one. Under `<bdo dir=rtl>` a syllable's glyphs are turned
with the other characters, so a sign drawn before its consonant shows after it.

It applies to the browser's page text, its canvas and SVG text (libbrowser
`text/shape.c`), where a caret, a selection and a line break still move by
grapheme cluster, and to the text of libkeiland (`ui/text.c`): widths, drawing
and cutting. Where libkeiland and Settings cut or wrap a string themselves
(`kl_text_fit`, `kl_text_break`, the text area and the licenses page) no cut and
no line break comes between a character and the signs of these scripts after it
(`truetype_indic_signs`). The terminal, the text editor and the compositor's
titlebar draw the characters in the order written.

Arabic text is drawn with Noto Sans Arabic (`keiland-arabic.ttf`), and in the
browser each letter of U+0621 to U+06D3 takes the glyph of its isolated, final,
initial or medial presentation form, chosen by its neighbours, with lam and a
following alef as one ligature (libbrowser `text/arabic.c`, whose table is made
from the Unicode Character Database by `tools/gen-unicode-arabic.py`). A vowel
mark stands at its letter's left edge. A web font without a form leaves the
letter to the bundled font. A word cut between two lines (`overflow-wrap`,
`word-break`, also in a textarea) keeps the forms its letters have in the whole
word. In a control's text a caret between a lam and its alef stands at the
middle of their one glyph. The caret between two runs stands at the end of the
one with the lower level. The limits: where there is no bidirectional order
(the terminal, the text editor and SVG `<text>`) the letters run left to right;
letters split between two elements or set apart by `::first-letter` are not
joined to each other; the joining passes over the marks of U+0610 to U+06ED
only, so a mark of U+08D3 to U+08FF, a left-to-right or right-to-left mark or a
soft hyphen between two letters parts them; mark positions are approximate (GPOS
is not read); there is no Nastaliq face.

### Right-to-left text in the applications and the compositor

`truetype_bidi_runs` (libtruetype `bidi.c`) puts one line of UTF-8 text in the
order it is drawn: the Unicode Bidirectional Algorithm without its explicit
formatting characters, which are neutral, so that a file's name cannot be turned
round by them. The classes of the characters are in `userland/desktop/bidi.h`,
which libbrowser's own order of a line shares. `truetype_arabic_form`
(`arabic.c`) gives the joined form of an Arabic letter and `truetype_bidi_mirror` the
mirror image of a bracket.

- libkeiland's `kl_text_draw`, `kl_text_width`, `kl_text_fit` and
  `kl_text_break` use them for every string with Hebrew or Arabic text. The
  direction is that of the string's first strong character. A string still
  starts at the left end it is given: nothing is aligned to the right.
- The width of a string's start is not where the rest of such a string stands.
  A program that draws a caret or a selection asks `kl_text_place` and
  `kl_text_spans` (KL_VERSION 144), as the field, the text area and Files'
  rename do. Without right-to-left text they give the same as `kl_text_width`.
- The compositor draws titles and its own panels with `wayland/line-order.c`. A
  line with right-to-left text that is too long is cut at its end, not in its
  middle. In the title bar's text field the caret, the selection's grounds and a
  click follow that order (`glass_text_caret`, `glass_text_spans`), except while
  the input method composes text. A line without right-to-left text is placed by
  the widths of its beginnings.
- The left and right arrow keys move in the order the text is written. Each line
  of a wrapped text takes the direction of its own first strong character.

## libbrowser: where glyphs stand

The layout places each glyph of a line in 1/64 pixels. A horizontal run's
glyph is drawn on the nearest quarter of a pixel, as Chromium on Linux does:
its outline is moved right by the quarter (`truetype_set_shift`) and its
picture is cached apart for each of the four quarters (`text_glyph_at` in
`text/font.c`; the CPU and GPU painters both take it). The baseline, a
vertical run, a colour glyph and canvas and SVG text stand on whole pixels.
`BROWSER_TEXT_PHASE=0` puts every glyph on the nearest whole pixel instead
(`TEXT_PHASE_DEFAULT` in `text/text.h`).

## libbrowser: line breaks in Thai and Lao

Thai and Lao write no spaces between words. The browser holds no dictionary:
`text/linebreak.c` lets a line break between the clusters of their writing (a
leading vowel with its consonant, the vowels and tone marks with theirs, the
vowels written after and the repetition and abbreviation signs with what is
before them), also under `word-break: keep-all`. So a line may break inside a
word, where Chromium, which has a dictionary, breaks between words. Khmer and
Myanmar are not broken this way.

## libbrowser: ruby in the line layout

The Browser App's engine, `libbrowser`, lays out ruby
(`userland/desktop/libbrowser/layout/inline.c` and `ruby.c`). An annotation
(`rt`) is an atomic block of one line. In the line, each annotation and its
base form a column that lines do not break inside: a piece for the room before
the base, the base's own text pieces, and a piece for the room after it, which
stands for the annotation's box. The two room pieces take what the narrower of
the base and the annotation is short of, and what a wider annotation reaches
over beside the base. Once a line is made, the annotations of each nesting
level share a baseline over or under their bases, and the line moves down as
far as they need more room than the line above leaves.

Text emphasis marks (`layout/emphasis.c`) are given room by the same rule: a
mark is drawn at half the text's font size past the ascent, or under the
descent, of the text's font, and the line moves down as it does for an
annotation. A vertical line is not moved for its marks.

## libbrowser: MathML

A MathML formula is laid out by `userland/desktop/libbrowser/layout/math.c`
(MathML Core). `display: math` is not a display of its own: it is `block` or
`inline-block` with a flag (`CSS_DISPLAY_MATH`), so code that does not know
MathML treats the box as a block. `math.c` places the children of rows,
fractions, scripts, roots, spaces and matrix cells (`mtd`) by their
baselines; a token element of one line is as tall as its text's ink. The
lengths come from the MATH table of the element's font (`text_font_math`);
a font without one gets stand-ins made of its x-height and underline
thickness, as the comment at the top of `math.c` says. `font-family: math`,
which the user agent's sheet gives `math`, is the system's Noto Sans Math
(`text_select_math`), whose table also sizes scripts for `font-size: math`;
`mi` writes a single letter in mathematical italic (`text-transform:
math-auto`). The display list paints the bar or line in the text color after the box's own
background and border (`list_math` in `paint/list.c`), at least one pixel
thick, and the root's sign as a polygon filled by runs of pixels.

In a row an operator has room before and after it
(`layout/math-operator.c`): the `lspace` and `rspace` of the operator
dictionary of MathML Core for its text and form (`layout/math-operators.inc`),
which the form and the attributes of its `mo` change. A box that carries an
operator (a script of one, a row whose only child that is not space-like is
one) is an operator too, and the room goes around it in the row outside.

A stretchy operator of one character is as tall as the rest of its row: the
row lays its parts out as they are, gives the operator's `mo` their reach
above and below the baseline, and lays it out again. The glyph is the first of
the font's size variants that is tall enough, else an assembly of the parts
(MATH table's MathVariants, `text_math_stretch`); large operators of display
style and root signs are chosen the same way. The text keeps its place
without showing, and the box paints the glyph (`list_math_glyph`).

The things under and over a base (`munder`, `mover`, `munderover`) and the
scripts around one (`mmultiscripts`) are placed by `layout/math-scripts.c`.
The gaps and shifts of limits come from one of three groups of the MATH
table's constants: a large operator's (upper and lower limit), a horizontal
stretchy operator's (stretch stack), or else a bar's (overbar and underbar),
where `accent` puts the thing over at the accent height and `accentunder`
leaves no room under.  A movable limit of compact style is placed as a
script instead.

An `mo` of one character that stretches horizontally is made as wide as the
widest of the parts that do not stretch, and an operator at the base of an
outer such element is stretched by that one.  Its glyph is the size variant
nearest the target, else an assembly from left to right; a font without one
for `^`, `~`, a macron or a low line is given the combining mark of the same
shape.  The box is as wide as what is drawn.

A MathML element's `mathcolor`, `mathbackground`, `mathsize` and
`scriptlevel` are presentational hints (`color`, `background-color`,
`font-size`, `math-depth`), weaker than the page's sheets; `mathsize` takes a
length, a percentage or a math function and none of `font-size`'s keywords.

An `mpadded` is a row whose width, height and depth, and whose content's
place (`lspace`, `voffset`), its attributes override.  In a box wider than its
content a row keeps the content at its start, the `math` element in the
middle.  A right-to-left element is laid out as above and then turned round:
its children and lines go to the other side, a stretched or large bracket is
drawn by its mirror image (`text_mirrored`) and a root's sign as its polygon
turned.

## libbrowser: content that is skipped, and size containment

`content-visibility` lets a box skip its content, and size containment gives it the size of `contain-intrinsic-size` in
place of its content's. The page remembers the size of the content box, as inline and block sizes, at each rendering update
for every box with `content-visibility: auto` or an `auto` in `contain-intrinsic-size` whose content is laid out, and a box
whose content is skipped has that size again. It is forgotten when a box is made without `auto` on the axis, and when the
element has been out of the document for a rendering update.

Under size containment a replaced element takes `contain-intrinsic-size`, or nothing, in place of its picture's size and
ratio (a canvas with both size attributes keeps their ratio), and a form control takes it in place of the size its
content gives it.

An element with `content-visibility: auto` hears `contentvisibilityautostatechange` after a rendering update judged it
otherwise than its last event told (the first judgement included), each in a task of its own.

Skipped content is not painted, so `innerText` leaves it out, and a `ResizeObserver` reports an element in it only once it is
shown. A selection that reaches into an element with `content-visibility: auto` has the page show it in the same task, so
that its text is selected and copied.

## libbrowser: a picture, a sound or a video opened by itself

A response of an image, audio or video type (`page/resource.c`) is not read
as markup: the page makes its own small document with an `<img>`, or a
`<video controls>` for a sound or a video, of the response's URL
(`page/page.c`). The element takes the response's bytes once in place of a
fetch, and only that read is outside the page's `img-src`: another URL, a
frame and a CORS request are fetched and judged as usual. A local sound or
video file is read by the media element, not by the page.
A response with no byte of a sound or a video gets a line of text alone, with no
element that would ask for it again.

## libbrowser: PDF documents

A PDF is shown in a viewer where its reader, `keiland-pdf`, can be started
(`page_pdf_available`); elsewhere, such as on a system that cannot narrow a
process's rights, it is a file the browser cannot show, and
`navigator.pdfViewerEnabled` is false. The same viewer serves a PDF opened as
a page and one in an `iframe`, `object` or `embed` (`page/page.h`,
`pdf/pdf-view.c`). The viewer's document is fixed markup, with nothing of the
PDF, its name or its title in it, and it has an origin of its own, so the page
around it cannot read what it shows.

Each document has one client, one thread and one reader process, `keiland-pdf`
(`pdf/pdf-client.h`; see [The PDF reader's process](security.md#the-pdf-readers-process)).
The page's thread never waits for the reader: it puts requests on a list and
takes answers off one.

The viewer asks the links of the pages on the screen and keeps those of up to
32 pages. A click or a tap on one moves to its page and height, or follows an
`http` or `https` URL (the frame's only, for a viewer in a frame) with no
referrer; other schemes and a mouse moved from where it was pressed do nothing.

Text is selected by the viewer in its own characters, not in the page's
`Selection` (`pdf/pdf-text.c`): a press and drag, double and triple clicks,
Shift, a finger's long press and Control with A; the characters of a page are
asked of the reader only when a selection reaches it. A copy puts plain text,
a newline between lines and pages, on the clipboard once its pages are read,
and is given up past 4 MiB with a note.

A reader is started only for a document that shows. The browser keeps the
document's bytes in its own memory and sends them down a pipe each time a
reader starts. The pixels come back in a shared file of two slots, and the
browser copies them out before it uses them.

A client is let go at four places:

- its frame is removed, or shows something else;
- the page is destroyed;
- the page is put away for going back (only the reader ends; the bytes stay);
- the document is collected.

What is left to do after that is done by the client's thread, and the page does
not wait for it. Only the end of the browser waits, at most 2 seconds.

The limits (`pdf/pdf-client.c`):

| What | Limit |
| --- | --- |
| One file | the smaller of 256 MiB and a third of a reader's memory |
| All documents' bytes | an eighth of the machine's memory, at most 512 MiB |
| A reader's memory | an eighth of the machine's memory, from 256 MiB to 1 GiB |
| Readers at once | as many as fit in a quarter of the memory, 1 to 4; 3 for one page |
| Time to open | 30 seconds |
| Time for one request | 20 seconds |
| CPU time of a reader | 600 seconds |
| Restarts of a document | 2 |
| Pages shown | 100,000 |

A page a reader was drawing when it died, or was ended for being too slow, is
left white with a note, and a new reader draws the others. The document is
given up, with one line that says why, when the reader says it cannot be shown,
when a reader fails while opening it or reading its page sizes, or when a third
reader fails while drawing it. A reader that used up its CPU time is replaced
without being counted.

A password is typed into a field of the viewer. The browser wipes its copy once
it is written to the reader and does not remember it, so it is asked for again
when a new reader opens the document. It is not written to the log (see
[Typed text in logs](#typed-text-in-logs)).

## PDF Viewer: the document's reader

PDF Viewer (`userland/desktop/pdfviewer/`) reads and draws no PDF in its
window's thread. Each document has one worker thread (`worker.h`), and the
worker has one reader, `keiland-pdf` (on FreeBSD, a thread of the viewer; see
[The PDF reader's process](security.md#the-pdf-readers-process)). The window
never waits: it puts one question to the worker and takes the answer later,
one question at a time. The first answer gives the pages, their sizes and the
table of contents; the document shown before stays until it comes.

Questions are asked in this order: the pixels of the pages in view, the words
of those pages (so that a press selects), the thumbnails of the sidebar, and
then the pages after and before the page in view.

A page whose pixels are not there yet is white. A page that has pixels of
another scale, after a zoom or a change of the window's size, is shown
stretched until the ones at the new scale arrive. A page that cannot be drawn
is left white, or keeps the pixels it had, and a note at the bottom left says
that a page in view lacks something.

A question is given 10 seconds, and opening 30. A reader that ended is replaced
and the question asked once more; one that said nothing or a wrong thing is
replaced by the next question. After eight failed readers the document is given
up.

## libbrowser: transform lists of SVG elements

The text of the `transform` (`patternTransform`, `gradientTransform`)
attribute is the truth. The lists and their `SVGTransform` objects are kept by
the script group `svg-values` (`bind/surface-js/svg-values.js`), which reads
the attribute again only when its text changed. A change of a list, of a
transform in it or of its matrix writes the whole attribute, so it goes the
ordinary way of a DOM change. An `animVal` list is read-only.

## libbrowser: a fragment put into a frame's source

A source of an `<iframe>`, an `<object>` or an `<embed>` that names the address
of the document it shows but for what follows `#` keeps that document and goes
to the fragment in place, with the events and the history of a navigation of
the document's own. The address compared is the one the document has now, not
the attribute's earlier value. Nothing is fetched and no beforeunload is asked.
An iframe's `src` set by a script goes at once; another change goes from the
page's next scan of its frames.

Who asks changes what comes of it. A window of the frame's origin replaces the
entry when the address is the same or the document still loads, and adds one
otherwise; a window of another origin always adds one; its `replace()`, and an
`<object>`'s or `<embed>`'s source, replace it. An element whose document the
page cannot reach hears `load` when a document that has loaded goes there, and
nothing when a listener cancels the move. A move whose document has changed its
address in the meantime (a script of another frame may) is not dropped: the
source is loaded whole instead.

A document of a thread of its own (an iframe of another origin) goes there the
same way, on its own thread. The embedding page compares the address with the
one the frame's history keeps for the document it shows, which the document's
own changes of its URL keep current and which no script of the embedding page
reads. It drops a load on its way and asks the frame, which compares again: a
document whose address differs by then answers that it was not moved, and the
source is loaded whole. The frame answers once it has moved, and the element
hears `load` if the answer is to the latest request; a move a listener cancels,
or one before the document's `load` (which the element hears anyway), is not
answered. A load of another document that was on its way does not replace the
document afterwards.

A document whose base is inherited (an `about:blank` document) is loaded again,
as is every source that differs in more than the fragment.

A source attribute given the value it has loads it again: the attribute's
change is noted on the element (`child_set`) and lasts until a load, a move to
a fragment, a navigation or the removal of the element takes the source
(`dom_embedder_source_take`); `document.open()` takes it too, so that the
reload does not replace what is written. The load's history entry takes the
place of the current one when the address is the one the document shown has
(a document of another origin or of another thread does not tell it, and gets
a new entry), for an `<object>` or an `<embed>` always, and for a `replace()`.

## libbrowser: documents inside an object or an embed

- An `<object>` or `<embed>` shows a document by the same load as an
  `<iframe>` (`page/frame-load.c`).
- A document of another origin or of a `data:` URL stays on the page's thread
  with an origin of its own, and neither it nor the page reads the other; only
  an iframe may get a thread of its own.
- A picture's bytes go from that load to the page's picture table, so they are
  not fetched twice.
- Only a picture follows the response's `Cross-Origin-Resource-Policy`
  (`net_http_resource_allows`); a document does not. A no-cors request of a
  picture, a script, a style sheet or a script's `fetch` follows it in the
  network layer (`net_http_resource_refused`): each redirect's response and the
  final one, from the cache too, make it a network error.
- The type is decided as for an iframe (`page_document_choose`); only a picture
  is left to the page's picture table. Data of a type that is not shown is
  `error` for an object, which shows its fallback content; an `<embed>` with a
  `src` keeps an empty box of 300 by 150.
- A document an `<object>` or `<embed>` has loaded takes the pointer, the wheel,
  touches, the keys and the focus, and is painted again as it changes, as an
  iframe's does. `page_frame_holds` tells where the user's input goes (an element
  that shows a picture, its fallback or nothing takes it itself), and
  `page_frame_embeds` where the page's own walks go down into documents. Even one
  of another origin runs on the page's thread.

## libbrowser: canvas 2D

A 2D canvas draws in one of two ways (`userland/desktop/libbrowser/canvas/`).
Into its own pixels, which the page then composes like an image; or as a
record of what it drew, with no pixels: runs of quads of whole pixels, each a
color, a coverage and perhaps a mask (glyphs and shapes), a gradient that
paints them (below), or a picture drawn apart (patterns, images, and
gradients not kept as such). Every run is numbered from the start of
the canvas, and a clear of the whole canvas drops the runs before it.

The drawing thread draws a record on the GPU (`paint/canvas-gpu.c`) into the
canvas's picture, only the runs after the number the picture already holds,
before the page's own pass. The CPU draws the same record where no GPU does
(a view without one, a picture the GPU side refused, a page read back), and
gets the same pixels as drawing directly; the GPU's differ slightly, as it
rounds as it blends.

A canvas starts a record only where nothing under the drawing is kept: its
first drawing, or one over the whole of it. A record is drawn into pixels
(settled) when the script reads or writes pixels, draws the canvas into a
canvas or a pattern, grows the record past its limits (the canvas's own bytes
or at least 1 MiB, more to send than one picture, 2 MiB of glyph masks, 1 MiB
of other masks, 8 MiB of pictures, more than 64 different gradient ramps, a
picture side over 1920), when the GPU
refuses it, or when the device goes. After settling, the canvas draws into
pixels for a growing number of drawings over the whole of it (1, 3, 7, up to
63) before it records again. A context with `willReadFrequently` never
records, nor does a canvas under 128 by 128 pixels or over 4096 on a side; the
drawing side keeps at most 32 pictures and 128 MiB between frames.

A canvas records by default where the view's GPU passes
`paint_gpu_canvas_edge`: it blends into and samples the pictures, samples the
linear places the masks and pictures are read from, takes targets 4096 on a
side, and is an Intel, NVIDIA or AMD GPU or a device on the CPU. Other GPUs
draw canvases into pixels. `BROWSER_CANVAS=cpu` turns records off;
`BROWSER_CANVAS=record` records on any GPU, and without one.

Unless `BROWSER_CANVAS_FILLS=off`, a record keeps a gradient's
fill as what it paints from: a run of quads with the gradient's geometry, the
global alpha and the ramp of its stops (2048 premultiplied colors, made once
for a gradient and shared by equal ones). The CPU colors such a run pixel by
pixel as drawing directly does; the GPU by a shader
(`canvas-gradient.frag`) that reads the ramp from a band of 128 rows at the
bottom of the pictures' place, one row per ramp a frame draws, and finds each
pixel's place on the gradient as `paint/vector/vec-gradient.c` does. A
gradient the shader's single precision would paint otherwise (numbers over a
million, or a radial one whose point of radius 0 falls on a pixel's centre)
is drawn apart. Where a linear or conic gradient of opaque colors, or an opaque
pattern repeating both ways, fills the whole canvas, the canvas is first filled
with black, which starts a record there; the fill covers it.

A pattern is recorded the same way: its fill holds the picture's pixels and how
a canvas pixel maps into them, with the directions that repeat, the smoothing
and the global alpha, and `createPattern` holds the source's pixels in place of
a copy, so that patterns made of one picture share it. The CPU samples such a
run as drawing directly does; the GPU keeps the picture in the place `drawImage`
keeps its parts, and `canvas-texture.frag` reads the four nearest texels, wraps
and blends them. A picture too large for that place, or larger than the canvas,
and numbers beyond 65536 at the canvas's corners (where single precision would
read other texels) are drawn apart.

With the same setting, `drawImage` of a picture that keeps its pixels by a hold
(an image, a video's frame, an ImageBitmap or a canvas) is recorded as a run
that holds those pixels and the placement: the part of the picture read, the
rectangle drawn into and the map between them. Nothing draws into pixels
another holds, so they stay as they were. This applies where the transform only
moves and stretches, the clip is a box of pixels, the compositing draws on the canvas
itself, the downscale needs no area averaging, and the part is at most 2048 on
a side, 4 MiB and the canvas's own bytes. The CPU samples such a run as
drawing directly does. The GPU keeps each part, told apart by the picture's
serial, the size read and the part, in a place of its own (2048 by 2048,
16 MiB, made with the first), from frame to frame, and samples it by a shader
(`canvas-image.frag`) that blends the four nearest texels itself. The columns
and rows the rectangle covers in part are drawn apart from the middle, so their
coverage and sample points are the CPU's. A full place is emptied and the
frame staged again once; a canvas that still does not fit is drawn by the CPU.
A record holds at most 1024 different parts, 8 MiB of them and 64 MiB of the
pictures they are of. A part counts nothing against what a frame sends, as the
GPU keeps it.

A picture drawn turned, skewed or mirrored, or in a clip of another shape, is
recorded as a fill of its pixels, as a pattern is: the map from a canvas pixel
into the user's space, the rectangle the point is kept on and the map from
there into the picture, whose part's edge pixels stand for what lies beyond.
The CPU samples it as drawing directly does, and `canvas-texture.frag` as it
samples a pattern, so the picture's pixels stay where the GPU keeps them from
frame to frame. A downscale that needs area averaging is still drawn into
pixels.

A drawing under a `globalCompositeOperation` other than source-over, or with a
shadow or a `filter`, is made into a picture of its own
(`canvas/canvas-mode.c`). Where the mode changes pixels only where the shape
is (source-over with a shadow or a filter, source-atop, destination-over,
destination-out, lighter and xor), a record that keeps fills takes the picture
as a run of that mode, with the clip's coverage in its alpha: the CPU lays it
by the mode's formula, the GPU by a fixed blend (pipelines made when first
drawn). Under a clip that covers pixels in part, the shadow and the shape are
two runs rather than one, and lighter, whose sum saturates, is drawn into
pixels; so are destination-out and xor on an opaque canvas, whose alpha must
stay 1, and the other modes. With a shadow or a filter the picture's window is wider than the
canvas: it reaches what the filter spreads, or casts a shadow, onto the pixels
the clip leaves. The filter runs the functions the page's own `filter` runs
(`paint/blend.h`) over the picture with its paint's alpha, before the global
alpha. The shadow is the filtered picture's alpha blurred and moved, in the
shadow's color (`canvas/canvas-shadow.c`), laid by the same mode before the
drawing itself.

A canvas with a `bitmaprenderer` context (`bind/canvas-renderer.c`) holds the
picture of the last ImageBitmap given to it without copying its pixels, and the
page shows that picture stretched over the size the canvas's width and height
give. drawImage and createPattern take the picture at its own size, while the
canvas read whole (createImageBitmap, toDataURL, toBlob, convertToBlob) is the
attributes' size.

A canvas whose drawing went to an OffscreenCanvas
(`transferControlToOffscreen`, `bind/canvas-placeholder.c`) holds no pixels of
its own: drawing on the OffscreenCanvas only notes it in its window. The next
rendering update, after the animation frame callbacks, holds the picture's
pixels once more, gives them to the canvas element and writes its width and
height attributes to the picture's size, and the canvas keeps that picture
until another comes.

An OffscreenCanvas transferred to another agent carries a hidden message port
with it (`bind/prelude/messaging.js`), over which the update sends each
picture to the canvas element's agent. That end puts the picture on the canvas
and answers at its next frame, and the OffscreenCanvas's end sends the next
only after the answer, so pictures never pile up and the last one always
comes. Where ports cannot cross, a message of one heap hands the placeholder
over to the OffscreenCanvas it makes.

## libbrowser: drawing the page on the GPU

The renderer (`userland/desktop/libbrowser/paint/vulkan.c`) draws the page's
list as instances, one for each item or piece of an item. It stages them as
`struct gpu_instance` and writes each to the buffer the vertex shaders read as
`struct gpu_item`, 30 floats packed by `gpu_item_pack` (`paint/instance.h`).
The shaders' sources are in `paint/shaders/`; `regenerate.py` there compiles
them into the checked-in `paint/shaders.h`.

### The limit of 32 words

The Raspberry Pi's GPU (VideoCore VI in the Pi 4, VII in the Pi 5) passes at
most 32 words into a vertex shader and into a fragment shader, and its
compiler refuses a shader that takes or gives more. Every shader of the
renderer stays within that, counting each component of each variable. A
shader that needs one more value is split into two that each take what they
read, not given a longer list; a packed field may carry two meanings only
where the kinds of instance that use them never meet.

### The ways of drawing an instance

Each instance is drawn by one of these:

- the long shader (`display`), which draws every plain kind and takes what no
  other way does;
- the blurred shadow's (`shadow`) and the glyph that shows an image's
  (`tile`), which the long shader does not stand in for;
- the short ways, which read less for each pixel: a plain rectangle, without
  blending or with it (`flat`), a run of at least four glyphs (`glyph`) and an
  image with no rounded clip on whole pixels (`image`).

The renderer is not made without the pipelines of `display`, `shadow` and
`tile`. A short way whose pipeline cannot be made is not taken, and its
instances go to the long shader.

An instance carries one rounded box for the clips around it: each corner is that
of the clip that cuts the instance deepest there, so that rounded clips one inside
another cut together. Neighbouring corners share an edge of the box; where their
clips' edges differ, only the deeper corner is cut.

A large rounded rectangle (4096 pixels or more) on whole pixels is staged in
seven pieces, so that its middle and straight edges take the short way and
only the corners take the rounded one. An image that large that a rounded clip
cuts, or whose rectangle ends between two pixels, is drawn piece by piece
under a scissor: the whole pixels clear of the corners by the short way, and
the corners and the strips one pixel wide along the fractional edges by the
long shader, which covers a pixel only in part.

One run of commands changes the pipeline at most 128 times, because a driver
may hold a bounded number of draws in one render (PowerVR 512) and go on in
another, which stores and loads every tile. Past that the rest is drawn by
the long shader, except for the blurred shadows, the glyphs that show an
image, and the images of 65536 pixels (256 by 256) or more, which keep their
ways and pieces whatever the count. Few of those are seen at once; a smaller
image takes the short way or pieces only under the limit, so that a page of
many small ones does not make many times the draws.

### Groups

A group that filters, turns, fades, blends or isolates what it holds is drawn into
a picture of its own and composed (`paint/layer.c`). The Raspberry Pi cannot do
the parts below. For each, the CPU renderer draws a group and the result is
shown as an image, so only speed is lost:

- `blur` and a `drop-shadow` with a blur of more than 0: the blur's shader is
  refused (both GPUs), and only the group that has them is drawn by the CPU; the
  pictures of the groups around it stay the GPU's;
- `mix-blend-mode` other than `normal` and `plus-lighter`: the blend's shader
  is refused (both GPUs), and the group of the page (the outermost one around
  it) is drawn by the CPU, as is one that holds a group that blends and also
  has such a blur (that group alone would not have the pixels under it);
- `backdrop-filter` on the Pi 4: the shader that reads the page under it is
  refused there; the Pi 5 draws it on the GPU. On the Pi 4 a backdrop filter
  that is in no group has only its own rectangle drawn by the CPU.

A group that no picture can be had for (pictures more than 8 deep, too many of
them or of their passes in a frame, too large, or no memory for them) is drawn
by the CPU alone in the same way, inside the pictures around it. When the CPU's
picture has no memory either, or the group blends, its items are drawn without
the filter or the blend, and the pictures around them are not kept: the next
frame draws them again.  A turned group is drawn by the CPU too, so that it is
turned however many a page has; it is drawn again in every frame.  A group that
only fades, and one that blends inside a picture without being turned or
filtered, is drawn as its items are instead; inside a picture, when room in the
frame was lacking, the pictures around it are not kept either.

An element's `opacity` below 1 fades the element and all it holds as one picture,
so that what one part covers does not show through it. The painting
(`paint/list.c`) makes a group of it and decides at the group's end how it is
faded. When the group does nothing else and no item covers a part of another (a
line of text, an icon, tiles side by side), each item is faded by itself, which
looks the same and takes no picture. Otherwise the group's item carries the
opacity (`faded`, `fade`) and its picture is composed with it. The test compares
the items' rectangles by pairs, up to 64 of them; a group of more takes a
picture. The opacity is not in the key of the group's own picture, so an
animation of the opacity alone draws the picture once and composes it again each
frame. A fade that no picture can be had for is drawn as its items, each faded,
by the GPU: it looks a little different and costs nothing more. The CPU renderer
draws a group that only fades straight onto the page and mixes the page's earlier
pixels back in.

Two cases are not one picture: an inline box that is not a layer of its own
fades item by item, and a box inside a transformed, filtered or clipped box that
holds a positioned child fades in two parts, as the painting order puts that
child in a group of its own.

The CPU runs only so much of the `url()` filters' programs in a frame, counted
as pixels times the weight of the program's steps (`paint/software.c`). Which
boxes get their program is decided from where they stand in the document and
from the window's size, not from where the page is scrolled: in list order, a
box keeps its program when every scroll position at which it is seen still has
room for it (the budget is kept for bands of scroll positions, a box that stays
with the window counting at all of them). So a scroll never adds a filter to a
box or takes one away, and a later box may keep its filter where an earlier one
did not, when it needs less room there. A program computes only on what its
filter region and its shadows' offsets reach, which is what is counted.

### Checking the shaders and the drawing

`BROWSER_GPU_DRAW=noblur` draws as a device that refuses the blur's shader,
`BROWSER_GPU_DRAW=long` draws everything with the long shader, and
`BROWSER_GPU_CHECK=1` draws each frame both ways and counts the pixels that
differ. Three host tests cover the shaders:

    sh tests/browser-shader-words-host-test.sh
    sh tests/v3d-paint-shader-host-test.sh
    sh tests/browser-paint-pack-host-test.sh

The first counts the words of every shader in the generated headers and needs
no compiler. The second compiles them with the Raspberry Pi's shader compiler
(the one in `src/drivers/gpu/videocore/compiler`) for both GPUs and expects
only the refusals above. The third draws the items by the short ways, the
pieces and the composition on the host's Vulkan (lavapipe) and compares the
pixels with those of the reference shaders it keeps.

## libbrowser: find in a page

`browser_view_find` searches the page shown, its shadow trees and the frames of its own agent in three steps.
It gathers the text once from the layout boxes (`page/find.c`), parted by a unit of 0 at each block, line break, control and picture, with the annotations of a ruby after the text around them; the copy stays readable when the layout goes, and the collector keeps its documents (and its nodes, once a tree changed) alive.
It folds the text into keys (`page/find-text.c`, `find-fold-table.c`): letters of either case and width, accents and both kana are one, white space runs are one space, and what cannot be seen is left out.
It matches the words' keys with a Knuth-Morris-Pratt table, a few milliseconds a round, and tells `find_told` the count.
A changed page is read again after a rest of at least 250 ms (20 times what the last reading took), and the old count stands until the new one is done; a page shown anew is searched for the same words.
PDF documents, frames of other agents, text fields' values and skipped content are not searched.
The places are painted through the highlight table (`page/highlight.c`, over the custom highlights and a `::selection` rule), pale yellow, and the one marked orange, in black; scripts see neither.
A selection over a place (one a script or the person makes while the search goes on) is highlighted around it: the place keeps its own color (`page/editing.c`).
The first place from what is shown is marked (after a change of words, the first from the place marked) and brought into view, centered when out of view; a changed page keeps the mark on the same text without scrolling.
`browser_view_find_next` moves the mark round the ends; `browser_view_find_select` ends the search and selects the marked place.

## libbrowser: Back and Forward

The program's Back and Forward (`browser_view_go` by one step, the buttons,
Alt with an arrow and a mouse's two side buttons) stop at each history entry of
a document only once the user has pressed a mouse button or a key in it or in a
frame of it, or lifted a finger; an untouched document is left as a whole, and a
page that a script sent on to a new step without such a touch is passed over, so
that a redirect or entries a page added by itself do not catch the user.
`history.back()` and `history.go()` pass over nothing.

## libbrowser: leaving a page whose script runs

A navigation the program asks for (an address, a step through the history, a
reload) waits, as HTML has it, for the task the page runs: the page may stay
(an answer with no document, a file to save), and one that goes hears
`beforeunload` and `pagehide` after that task. A task that has not ended a
second later is stopped where it is, with the request it waits for, so that any
page can be left. In a view of its own threads the program never waits: the
navigation is an entry of the script thread's mailbox, and a thread of the view,
made when a navigation first finds a task running, watches the second
(`view/front.c`).

## The Browser App's tabs and the views behind

A window of the Browser App holds up to 32 pages in tabs, each with its own
view and threads ([shell/shell.c](../../userland/desktop/browser/shell/shell.c)).
The row of tabs is drawn by the shell itself
([shell/tabs.c](../../userland/desktop/browser/shell/tabs.c)) above the page,
under the compositor's titlebar with the location, so that one code gives it on
every system; it shows with two tabs or more, and not in fullscreen.

Only the tab in front is visible and has the window's GPU, video, fingers,
text input and titlebar.  A view behind is hidden
(`browser_view_set_visible`): its page runs its scripts and sound, timers at
most once a second, and commits no frame.  A request from a page behind is
refused (fullscreen, the clipboard, a security key); a sign-in code is offered
to the front tab's page only, and the question about a page that does not
respond is asked for the front one only.

A view whose first page has not come 0.2 seconds after the view was made commits
the frame of an empty page (`front_commit_empty` in
[view/front.c](../../userland/desktop/libbrowser/view/front.c)): the canvas
alone, in the color of a page that gives none in the program's color scheme.  A
new window or a new tab on a late page is therefore on the screen with the
location and the progress of the load, and stays there when the load is
stopped.  A page that comes sooner is the first picture.  A view that shows a
page keeps it until the next one comes.

A switch is made on the window's thread: the page shown lets go of what is
held on it (fullscreen ended, a security key's request answered as not
allowed, keys, buttons, fingers, composed text), the drawing thread stops, and
the view gives back the video, the GPU and the keyboard and is hidden; then the
new view is given the window's size, screen, colors and fullscreen, the GPU,
and is made visible, which commits a frame, and the drawing starts again.
Events the stop takes meanwhile may ask for another switch or a close; they
are carried out after it.  Closing the front tab shows its neighbor (the right
one, else the left) before the view is destroyed; the last tab closes the
window.

Tab past the last element of the front page, or Shift+Tab past its first,
gives the keyboard to the location's field, as Ctrl+L does. `libbrowser` tells
its program with the `focus_left` callback (in a view of its own threads it is
queued to the program's thread, and the page does not wait for it). The shell
takes it only for the page in front of a window that has the keyboard and is
not fullscreen, and does nothing otherwise: the next Tab then starts from that
end of the page. While the field has the keys the shell tells the page it has
lost the focus, and gives it back when the editing ends. The end of an editing
has no direction, so Shift+Tab out of the field leaves the page with no element
focused rather than on its last one.

A page asks to open another through the view's `open_window` callback, which
only queues a copy of the request; the main loop carries it out after the
views have run: a tab of the window that asked, or, for `window.open` asking for
a popup (or when that window is gone), a window of its own at the size asked
(at least 200x150, at most the screen).  A URL handed over by a later start
of the program opens in a new tab of the window it is handed to, or in a window
of its own when that window holds its 32 tabs or is closing.  The request carries
the number the page reaches the new window by, which the program gives to the
view it makes or gives back.  A page's request to close its window
(`close_window`) closes its tab as the person would, once the loop walks no
list.

The views of an instance that run their own threads share a registry of their
top-level windows (`view/opener.c`): a window is a number, and the pages of
one see another (`window.open`, `window.opener`) as an object made of that
number.  Messages and navigations wait in the receiver's row and are carried
out by its script thread; `window.close` asks the program.  A message port
sent to another view's window is bridged: an end of the view's port registry
stands for the other side, and the view's script thread carries what it
receives through the registry (at most 1,024 bridges a view; a bridge ends
with its ports, and a new document does not drop its messages).  A page is not
kept for Back and Forward while its view has a bridge.  A port past the
receiver's most arrives silent, and a message that cannot go cuts its bridge
with a line in the sender's console.  A document's
cross-origin opener policy gives its window a new number, apart from the
others.  `BROWSER_POPUP_OPENER=0` keeps the pages of a view from reaching any
other window.

## The Browser App's library

The Browser App records the pages visited and shows them in a window of its
own, the Library (Ctrl+H or Go, History).  The key is one of the page's first:
the view tells its program (`library_ask`) only when the page did not take it.

The history is the file `library/history` of the application's data directory
([shell/history.h](../../userland/desktop/browser/shell/history.h)): a header
with a version, a generation and the time of the last pruning, then one line
for each visit and each later title of it, with tabs between the fields.
Appending adds lines; pruning (visits older than 90 days, and those beyond
50000) and erasing write the file anew with the next generation and rename it
over the old one.  A file of another version is left as it is.  The files of
the folder are read and written under a `flock` of its own lock file, so that
two instances of the program do not spoil each other; the folder is 0700 and
the files 0600.  A system without files of this kind (Windows) answers
`ENOTSUP` and keeps no history.

A thread of its own ([shell/library.c](../../userland/desktop/browser/shell/library.c))
does everything that waits for the disk, in the order asked, so that the
window never waits.  Visits are written without an answer; a load answers with
a list and wakes the program's loop, which takes it between two rounds.

The Library's window is not a page: it is a `kl_ui` window of the same
application and loop
([shell/library-window.c](../../userland/desktop/browser/shell/library-window.c),
drawn by [shell/library-view.c](../../userland/desktop/browser/shell/library-view.c)),
so that no page can read the history, and it shows no page's content other than
titles and addresses as plain text.  There is at most one; it lives only while
a browser window does, and opens pages in the browser window that asked for it
last.  It is read again when asked for again and when it gets the keyboard more
than a second after its last reading; closing it frees what was read.

The bar that looks for words in the page
([shell/find.c](../../userland/desktop/browser/shell/find.c)) is one for a
window, with its words kept per tab. One part has the keyboard at a time: the
page, the location's field or the bar, and the page hears of it through
`browser_view_focus`. The input and the view's `find_ask` and `find_told`
callbacks only remember what was asked; the round of the window's loop draws
the bar over the frames and calls the view's find functions once for what
happened since the last one.

## libbrowser: views that load at once

Every http and https request of every view goes through the instance's loader,
whatever the view's `enum browser_fetch` says; only files, `data:` and `blob:`
URLs are read where they are asked for. The value says who waits. In a view of
`BROWSER_FETCH_AT_ONCE` the calls that start a load (`browser_view_load`,
`browser_view_go`, `browser_view_open`, and `browser_view_process` for a
navigation a script made) return once the document is shown or has failed
(`view_arrive` in `view/view.c`). What the document embeds arrives while
`browser_view_settle` runs: the page's clock goes from timer to timer while
nothing is on its way, and by the time really waited while something is. A
request that never ends holds a settle for a bounded time. The timers then run
on to the budget, the page is laid out, and the settle reports `ETIMEDOUT` with
the page ready to be drawn.

## libbrowser: dedicated workers

A dedicated worker (`userland/desktop/libbrowser/view/worker.c`) is a thread
with a heap, a page with an empty document (its global) and a loader client of
its own. It and its owner (a window of the page's thread, of an iframe's thread
or of another worker) talk over a hidden pair of message ports of the view's
registry (`view/ports.c`); the owner's end stays with the `Worker` object, the
other is at home in the worker's window. Workers are made only by a view of its
own threads, and the `Worker` interface is shown unless `BROWSER_WORKER=0`
hides it.

Two locks guard them: the frames' registry lock (the list, each worker's state,
the registry) and each worker's own (its inbox and what other threads ask of
it), taken in that order, then the loader's. A worker ends from outside
(`terminate`, its owner's window going, its end of the pair being cut, the view
ending) by being marked and interrupted, never waited for: it begins no task
after the mark, its client waits for no request, and its thread destroys its
page, tells its owner by a note after every message it sent, sends on what
waited in its inbox, destroys its heap and is joined later by the page's
thread. Its `close()` ends it the same way once the task is done.

A view has at most 64 workers at once. A worker's heap has a limit of its own
(512 MiB). `BROWSER_WORKER_LOG=1` says on standard error when each worker
starts and ends.

The workers of a page that is put away for Back and Forward are put away with
it when all of them rest (their scripts have run, and they wait for no request,
no script and no stream of events) and there are at most 16: they stand still,
with their timers, their clocks and the messages sent to them, until the page
is shown again, and they do not count among the 64. A page whose workers are
busy, or more than that, is not put away: it unloads, its workers end with it
and it is loaded again when gone back to. The workers are put away before the
page hears `pagehide`, so what its handlers send them waits for the page to be
shown; a worker those handlers make is put away only if it is at rest by the
time they return, and otherwise the page is not kept.

A Content-Security-Policy governs a worker as Chromium's does. Its making is
asked of the owner's `worker-src`, or else `child-src`, `script-src` and
`default-src` (a list with `'strict-dynamic'` lets any be made); a refused one
ends with an `error` event, and the owner is told of a violation of
`worker-src`. A `blob:` or `data:` script runs under its maker's policies, a
script from a server only under those of its response's headers (with its
`Referrer-Policy`). Inside it, `importScripts` and `import()` are judged by the
worker's `script-src` (`'strict-dynamic'` trusts them), `eval` as in a page,
`fetch` by `connect-src` and a nested worker by the worker's `worker-src`.
A module worker's static imports are judged by its maker's `worker-src`, and
the worker's own policies come in once they are loaded, before it evaluates.

The root script of a module worker (`type: 'module'`) is fetched by its owner,
as a classic one's is, and what it imports by the worker's own thread, through
the module graph of its page (`page_run_worker_module` in `page/module.c`,
with the `credentials` of the options). The pair of ports opens when the call
that evaluates the root returns, so a top-level `await` does not hold the
messages back. A graph that does not load (a type that is not JavaScript, a
syntax error, an import that fails) runs nothing and ends the worker with the
failed note, which its owner hears as an `error` event; the reason is written
to the console only.

An object URL is kept by the window that made it, in its script side. Once a
window makes a worker, or is one, its prelude also gives each of its object
URLs' Blobs to the view (`objectUrlPut`, `objectUrlDrop`), which keeps a copy
of the bytes and the type in one table under the frames' lock
(`view/worker.c`); a window that does not find a URL of its own origin asks
there (`url_get`), and a URL goes when it is revoked or its window goes. The
table holds at most an eighth of memory (between 256 MiB and 4 GiB); beyond
that a URL works only in the window that made it, and the console says so. A
page without workers (or with `BROWSER_WORKER=0`) copies nothing.

## Terminal: the grid of characters

The terminal keeps a grid of cells, one character with its colours in each; a
wide character takes two. The widths are those of the C library's `wcwidth`,
from the tables of `src/libc/columns.h` (generated from the Unicode Character
Database, shared with the line editor), so that the grid and the programs
agree. A combining character (any character of no width) takes no cell: it is
kept with the cell before the cursor (the cursor's own while a wrap is pending
in the last column), and is dropped at the start of a row. A cell holds at most
four, as one number that names their list in a table of the process
(`userland/desktop/terminal/marks.c`), so a cell stays 16 bytes. The table
grows as lists arrive, up to 65535 of them; entries are not reclaimed, and a
full table (or no memory to grow it) drops further new lists. Copying gives
back the characters as they came. Finding composes the kana voicing marks and
the Hangul letters, and overlooks other combining characters.

The glyph atlas draws a cell with combining characters into a slot of its own:
the composed character when there is one and a font has it, else the base with
each mark laid over it (a mark with no advance centred on the base and moved
off it and the marks before it). A mark whose ink is more than one and a half
times as wide as the base's cells is not drawn. Such slots take at most a
quarter of the atlas; after that the base is shown alone. The table of drawn
characters is looked up before any font, and the entries that only share
another slot are limited to the same number, so the table keeps empty places.

A program that draws the whole window takes the alternate screen (`?1049`,
`?47`, `?1047`, as on xterm). The main screen's cells, cursor, saved place,
pending wrap and colours are set aside while it has it, and come back when it
leaves (`?47` and `?1047` bring back the cells and the saved place only). The
alternate screen starts empty each time and its rows never go to the
scrollback. A change of the window's size treats the main screen set aside as
if it were shown, so its rows go to the scrollback and come back the same way.

Each row, on the screen and in the scrollback, carries a mark saying whether it
goes on in the next one: the text ran past its right edge (`FULL`), or a wide
character did not fit in its last cell, which is then no text (`SHORT`). A line
break, an erase reaching the right edge, or the next row's text being erased or
moved away ends the mark. When the window's width changes, the rows that go on
are joined and laid out again in the new width, the trailing blanks left out
(their colour fills the rest of the last row), and the cursor, the view and the
selection stay on their characters; a copy joins them into one line. The
scrollback keeps its lines at the grid's width, so it holds 240,000 cells, at
most 8000 lines, and narrowing the window loses no text to the lines' padding.

The alternate screen is not laid out again, only cut or widened. Nor is the
long line under the cursor while a shell's line editor is at work (bracketed
paste on, main screen): the editor counts on the number of rows it wrote, and
moves up that many to write the line again; laying them out first would leave
the old head of the line on the screen, or erase the output above it. That line
is cut or widened row by row for the shell to redraw, the others are laid out.

## Touch input, on-screen keyboard and input method

The on-screen keyboard is drawn and controlled by the compositor itself. A
swipe from a bottom corner opens it: the QWERTY panel along the bottom from
the bottom-left corner, the flick panel at the side from the bottom-right
corner. Desktops such as GNOME run the on-screen keyboard as a separate
process. Keiland deliberately does not: it chooses a desktop that feels like
one piece over process separation, so that the keyboard, the windows and the
gestures share one notion of where a finger is.

The input method is one program (`keiland-ime`) that the compositor starts
and supervises. What it set and had not committed is thrown away when its
connection or its input method object goes. It speaks the standard `zwp_input_method_v2` and virtual
keyboard protocols, and applications receive text through the standard
`zwp_text_input_v3`. Standard Wayland input methods are built around a
hardware keyboard. They make touch input hard to do well, in particular
predictive conversion while typing on the on-screen keyboard. Keiland
therefore extends its input method beyond the Wayland standard. The input
method talks to the compositor's on-screen keyboard through Keiland's own
extensions, so prediction and the keyboard work together. These extensions
are internal, like the others.

The two compositions are separate: the flick panel keeps its own reading in
the compositor, and the input method composes what the hardware keyboard, the
QWERTY panel and the handwriting panel type. An Enter ends whichever one is
under way and does nothing else, whichever keyboard it is pressed on: a
hardware Enter without modifiers confirms the flick panel's reading and does
not reach the application, nor do its repeats and its release. Any other
hardware key confirms the reading and then acts. While the input method
composes, the flick panel's keys go through it like the others', so its Enter
confirms and its delete key shortens the composition.

The hardware keys of the Japanese input method follow the operations of ATOK.
Taking the last commit back (Ctrl+Backspace) depends on the surrounding text:
the input method deletes what it committed only when the application says that
it stands before the cursor, with no selection, and otherwise leaves the key to
the application. So an application tells the text before the cursor, without
what is being composed and never for a secret field, and tells none when it
does not know it. libkeiland's widgets tell the field's text, Text Editor the
cursor's line, the browser the page's field and the compositor its own fields.
The terminal tells the commits made in a row, and only while nothing was typed
or pasted after them, because it does not know the shell's line.

When part of a spelling is deleted (the small ya of *kya*), F9 and F10 write
the characters left of it as their kana, not with letters that stood for the
deleted part too. A note a learned SKK candidate carries (`word;note`) stays
in the file; the candidate shows and commits the word alone.

A commit or a deletion from the input method is answered: after its field has
taken it, the application tells the text once more, even when it did not change
(a full field, for one, takes nothing), so that the input method does not go on
from a text it only expects. A commit longer than one text event carries (255
bytes in libkeiland) reaches the field as several texts cut between characters,
all of them queued or none. The browser tells the page's text once the page has
taken the commit.

### Secret fields

A password or PIN field keeps the text input enabled, so that it can still be
typed into with the on-screen keyboard. The application says what the field
is with the content type of `zwp_text_input_v3` (purpose `password` or `pin`,
hints `hidden_text` and `sensitive_data`), in the same commit as the enable,
and sends no surrounding text. libkeiland's widgets do this for a secret
field, the terminal while a program reads a secret without echo, and the
browser for a password field.

While such a field has the focus, the compositor does not give it to the input
method (nothing is composed or learned) and does not log what is typed. The
on-screen keyboard shows letters (digits for a PIN) and no kana, and its
candidate, history and emoji tabs are off; paste stays. The input method's
language is not changed, and the keyboard's faces come back on leaving the
field.

## Panes whose widths the user chooses

Mail (`folders`, `messages`), Calendar (`calendars`, right-hand `panel`), Music
(`albums`), Photos (`lists`), Phone (`contacts`), Calculator (right-hand
`history`), Remote Files (`servers`), and Files (`places`, pointer
and touch only) let the user resize their side panes by dragging the gaps
between cards, double-clicking or double-tapping a gap to return to the
default, or moving a focused gap with the keyboard.

- **Three widths per pane.** Each pane keeps `chosen` (the user's chosen width
  in logical units, 0 when unset), `normal` (the default width the application
  supplies on each layout), and `now` (the width used for the current frame).
  Narrowing a window shrinks `now` without changing `chosen`, so widening the
  window restores the chosen width.
- **Shrinking order and limits.** When the window is narrower than the sum of
  shown panes, their gaps, and the main content's minimum width, shown panes
  shrink to their minimums in specification order (Mail: folders then messages;
  Calendar: right panel then calendars) before the main content shrinks. While
  dragging a gap, sibling panes stay at their current widths and the dragged
  pane is bounded by its minimum and the narrower of its maximum and the room
  left after siblings, gaps, and the main content's minimum (falling back to
  the pane's minimum when room is tighter, so it stays still).
- **Hit bands, fingers, and indicators.** At rest no handle is drawn. The mouse
  band extends `(gap + 4) / 2` units on each side of the gap center (at least 5
  units) and shows a centered 4×56 bar (`text_secondary`) on hover while no
  button is held outside; grabbing draws a full-height 4-unit `accent` line
  inset 16 units at top and bottom. The finger band is 32 units wide: a touch
  inside the gap (or ±4 units when the gap is 0) grabs immediately; a touch in
  the outer part of the band is passed to the application and watched until it
  moves 6 units (before `kl_ui`'s 8-unit drag threshold), where `|dx| >= 2|dy|`
  cancels the application's touch and takes over while vertical motion, a
  second finger, or 500 ms without moving leaves it to scrolling and long
  press. Double-click and double-tap (within 400 ms, moving less than 4 units)
  reset to default; Escape and touch cancel restore the pre-drag width; focus
  loss or a competing overlay finishes at the current width (`pn_let_go`).
  The pointer takes the left and right arrows over a band and keeps them while
  the mouse drags, and the plain arrow otherwise: each application passes what
  `pn_cursor` reports to `kl_window_set_cursor` once a round of its loop.
  Each visible gap registers a zero-width-clipped quiet button in `kl_ui` to
  join Tab order and draws a 2-unit `accent` focus ring around the bar; Left
  and Right move the seam by 8 units (40 with Shift, widening a right-hand pane
  on Left), Home and End jump to the bounds, Enter and Space reset to default,
  and Escape clears focus.
- **Live and guide dragging.** On fast frames (last whole-window frame at most
  40 ms), a drag updates pane widths live once per frame from the latest
  pointer position. If the last whole-window frame exceeded 40 ms, or two
  consecutive whole frames during a live drag exceed 40 ms, the drag runs in
  guide mode: pane widths stay fixed while only the 4-unit line moves (damaging
  the ±6 bands of the previously drawn line and the new line) and the new width
  is applied once on release.
- **Persistence.** Chosen widths are stored per application in
  `~/.config/keiland/<app>.conf` through `kl_settings_*` (`<app>.pane.<name>`,
  integer 0..2000, default 0; resetting removes the line). Changes are written
  on drag release, 500 ms after the last keyboard adjustment, and on exit.
- **Shared source rather than `libkeiland`.** The component lives in
  `userland/desktop/panes/` (`panes.h`, `panes.c`, `panes-keep.c`) and is
  compiled into the applications that use it, using only `<keiland/keiland.h>`
  and libc (`panes.c` touches no settings or internal widget symbols so host
  tests can link it alone). Keeping it out of `libkeiland` avoids freezing a
  public API and foreign-platform stubs before the interaction settles.
- **One place for gaps and corners.** Each application keeps its opaque and
  glass gap width and card corner radius in a `struct pn_look` table and builds
  its `KL_GLASS_CARD` panels with `pn_glass`, so a future unified layout with
  zero gaps only changes the look table and `pn_glass`.

### The bottom and top edges

A swipe up from the bottom 20 pixels of the desktop opens App Home. The strip
is a finger's: a touch that starts there is the swipe's, also over a window.
The mouse has the launcher for App Home, so its press in the strip goes to the
window under it (the frame that resizes it, or the body), and starts the swipe
only where no window is. Over a fullscreen window the same strip takes the
window back to a window, for a finger and the mouse alike. A press there waits
until it tells what it is: moved up first, it is the swipe, and the window
hears nothing of it, also when the swipe is given up; let go without moving, or
moved across or down first, it is the window's, which hears the press at the
point where it was made and then the rest (`kwl_glass_give_press`, `shell.c`).
The other buttons are the window's at once.

The bottom corners (28 pixels square) are the on-screen keyboard's swipe, over
the same strip too. Over a fullscreen window a press there waits in the same
way: moved inwards and up it is the swipe; let go without that, moved 40 pixels
along an edge, or moved again after 1.5 seconds, it is the window's from where
it was made. That holds beside the other corner's open panel. On an open panel
the same press is the panel's: the key under it acts when the press is let go,
or before the key another finger presses next, while the swipe still changes or
closes the panel (`keyboard_contact_give`, `keyboard.c`). Over a docked or
floating window it is that window's in the same way as over a fullscreen one,
after what the press does in the shell: the window comes to the front, and its
frame resizes it. The corner keeps the press where another edge's swipe begins,
within 16 pixels of the side and, for a finger, 20 pixels of the bottom
(`kwl_glass_corner_window`, `shell.c`), and on the desktop.

A swipe down from the top edge opens Wiseview: a finger's on a touch screen, or
two fingers' on a touch pad, where two fingers up from the bottom edge open App
Home.

**On a touch pad these two swipes begin with a rest.** A scroll often begins at
the bottom or the top edge and goes the same way as the swipe, so the fingers
say which they mean: two fingers laid on the edge and held there for a fifth of
a second (counted from the second one; they may shake by 2 mm) swipe from then
on, at any speed. Fingers that move further before that scroll at once, by the
travel held back so far too, with the time it took. Fingers are at the edge when
both landed within 10 mm of it, or one of them within 6 mm, as beside the left
and the right edges: a fingertip laid on a pad's edge is told as several
millimetres in. Only fingers that landed at the edge count: a scroll stays a
scroll until the fingers lift, also when it stops at an edge or comes to one
from elsewhere. After the rest a move that does not go inward scrolls as usual.
Some pads take a fingertip that rests at the top edge for a palm until it moves,
which the kernel tells by the slot's `ABS_MT_TOOL_TYPE`
([evdev](../specs/evdev.md)): such a contact moves, taps and scrolls nothing,
but the time it lay there is its rest once it becomes a finger within 8 mm of
where it came.  A tap is measured from there too, so one that lifts soon after
it became a finger clicks nothing.
The left and the right edges' swipes, three fingers and the touch screen ask no
rest (`touchpad.c`).

- On App Home two fingers down from the top edge without the rest close it
  following them, as two fingers down from anywhere else on the pad do; up from
  the bottom edge they turn its pages, as anywhere else.
- On Wiseview fingers down choose the current tile with the rest or without; up
  from the bottom edge they do nothing without it, and close it with it.
- With `--log-frames` the compositor writes a `KWL PAD edge=` line for each
  touch from these edges that went the swipe's way: the edge, `swipe` or
  `scroll` (the latter also for App Home's swipe down), the travel (micrometres)
  and how long the fingers rested (milliseconds).

**App Home and Wiseview do not lead to each other by a swipe.** While App Home
covers the desktop, the swipe down from the top edge does not open Wiseview,
and while Wiseview does, the swipe up from the bottom edge does not open App
Home. A screen covers the desktop while it opens, is open and closes.

- On a touch pad the swipe closes the screen it begins on, with that screen's
  usual fade and from wherever it is on its way. It does not follow the
  fingers, and the rest of the swipe does nothing. A screen that is already
  closing goes on as it is, and one that a finger or a button holds stays.
- On a touch screen, and for the mouse, the swipe does nothing: the screen
  shown neither closes nor moves.
- One function says what covers the desktop (`kwl_glass_covers`, `shell.c`) and
  one says which edge is dead then (`kwl_edge_swipe_dead`, `edge.c`). The touch
  pad, the touch screen and the mouse all ask them; no input path has a
  condition of its own.
- A dead swipe is the shell's until the fingers or the button lift, also when
  the screen that covered the desktop goes meanwhile. No window hears any part
  of it, and a second finger reaches no window under App Home or Wiseview.
- The dead strip is 64 pixels deep, as far in as a group of fingers from the
  edge may land. On App Home it is the output's whole width, for a finger. A
  tap there acts when it lifts (App Home's bar and launcher at the top;
  Wiseview closes, at the bottom), and a drag across the top turns App Home's
  pages.
- The swipes that close a screen stay: down on App Home from below the top
  edge, and down from the top edge on Wiseview, which chooses the current tile
  on a touch pad. A swipe down on App Home that begins while it is closing does
  not bring it back.
- Keys and buttons are not swipes and are not held back. The Windows key opens
  App Home also from Wiseview.

## Titlebar and system bar

The titlebar is Keiland's most visible feature.

- **Server-side decoration.** The compositor draws every window's titlebar.
  A client that asks for client-side decoration is honored, and a full-screen
  window has no titlebar.
- **One integrated bar.** The title, the application's menus, a search field
  and the application's buttons share the titlebar. The application gives
  their meaning through libkeiland. The compositor decides the layout, so
  menus and controls look and behave the same in every program. When room
  runs short, controls fold into a "..." popup in a defined order.
- **Floating and touchable.** The titlebar floats over the window as a
  rounded glass card, sized for a finger as well as a pointer.
- **The focused window.** The floating titlebar of the focused window has a
  tenth of the user's accent over its glass, in the light and the dark
  appearance and in every look, so that it is told from the others.
- **Docking into the system bar.** When a window is maximized, its titlebar
  merges into the system bar at the top of the screen. The window's menus
  and controls appear in the system bar's application zone, so a small
  screen keeps its full height for the content. With `--single` a title bar never
  leaves the system bar, which then has no button that brings a window back.

A click or a tap on a menu's name opens the menu, and it stays open until a row
is chosen, its name is clicked again, or a click falls outside it. On a touch
pad a finger that comes back right after the tap and moves would be a tap drag;
while a menu is open it holds no button and only moves the pointer to the rows,
and lifting it chooses nothing (`pad_drag_taken`, `input.c`). A mouse's button,
or the pad itself, pressed over an open menu and let go on a row chooses that
row.

The system indicator's popup, the popups it opens, the arrangement menu and a
client's popup with a grab are kept open in the same way after the tap that
opened them
(`kwl_bar_popups_open`, `status-panel.c`). In one that was open before the tap, a tap drag holds the button as elsewhere, so the popup's volume slider
follows it. A press or a tap outside closes them, and one on what opened them
does too.

A window without the keyboard is chosen and acted on by the same press: a press
on a titlebar's text field brings the window forward, gives it the keyboard and
starts the field at the release (a box's whole text selected), and a button or a
tab acts. So does a press in the window's body, which the program hears. Bringing
a window forward always gives it the keyboard, also when it already was the
window on top and the desktop's icons had it (a press on the desktop leaves the
windows' order alone). What was being composed where the keyboard was stays
there, committed once.

The system bar also holds the system's own controls (network, cloud storage,
bluetooth, sound, battery, input method, virtual desktops). They are driven by
the same compositor and reached by applications such as Settings through
libkeiland. While a user session is active, the compositor also supervises the
per-kind online synchronization daemons (`mailsync`, `calendarsync`,
`cloudsync`) when enabled by accounts, background settings, or held local state,
and the daemon of Remote Files (`remotefilesd`), which only its held local state
starts.
`mailsync` is started on a connection the compositor makes itself
(`WAYLAND_SOCKET`), so its news of new mail (`kl_system_mail_arrived`) is
believed by that connection and not by an `app_id` it could claim; a daemon that
loses the connection and does not end within 10 seconds is stopped. The
compositor also surfaces Cloud Storage sync progress, pauses, and error alerts in the
system indicator and its popup when a storage account and `cloudsync` exist.

The clock is part of the same pill as the status icons at the right end of a bar
and opens the same popup; it opens no application.

While any program records, the system indicator says so: an orange microphone while a
microphone's stream runs, a red dot while the sound being played is recorded,
each kept one second after the last such stream stopped, and a line above every
page of its popup says the same in words. The counts come from audiod, which tells no
identity, so the mark does not say who records. The mark is a notice only: it
stops nothing and grants nothing. Where the sound service does not count its
recordings (the Linux and FreeBSD ports, an older audiod) there is no mark, and
there is none where there is no bar (the lock and login screens, a full-screen
window).

### The system indicator

**The system indicator.** The pill at the right end of the system bar belongs to
the compositor: the recording marks, the input method's language, removable
media, Cloud Storage, Bluetooth, the network, the sound and the battery. A press
anywhere on it, the clock included, opens one popup, and a second press closes it;
no icon has a popup of its own there. The popup is 600 wide (the screen's width
less 16 where that is narrower) and is divided into pages, so that it is never
tall:

| Page | What it has |
| --- | --- |
| Controls | Tiles for the network, Bluetooth, Cloud Storage and the display; the volume and, beside it, a built-in panel's brightness |
| Cloud and Notifications | How far the sync has come, the newest notifications (without cloud storage, the notifications alone) |
| More | The input language, screen recording, the power mode on a machine with a battery |
| Wi-Fi | The network in use with its addresses; the other networks and the field for a key |
| Bluetooth | The devices connected, with a battery's charge where one tells it; the other devices; the switch |
| Power Mode | The battery's charge and state; Power Saving, Balanced and Performance |
| Display | The displays that show something; a built-in panel's brightness; the scale |
| Sound | The output and the microphone to use; the volume and mute in the head |

- A tile's "›" opens the Wi-Fi page for the network, the Bluetooth page for
  Bluetooth, the Power Mode page for the power mode and the Display page for the
  display, and for the cloud the popup it has of its own, and the rest of the
  tile acts. The "›" of the volume opens the Sound page. The foot has a button
  that opens Settings.
- The line at the bottom names the three pages. A finger that draws the popup
  aside, or two fingers on a touch pad, go to the page beside. A page longer
  than the popup scrolls within it, by a finger, the wheel or a touch pad.
- Left and Right change the slider that has the focus, move the focus when
  something else has it, and turn the pages without one; Tab, Up and Down move
  the focus; PageUp and PageDown turn the pages; Enter and Space press; Esc
  closes it. While it is open it takes every key. What cannot be undone is
  never done by Enter. The focus's ring shows only once a key is used.
- A press acts where it was let go, and only on the thing it began on: a list
  that changed in between gives the press to nobody, for its rows are known by
  what they name and not by their place.
- **Right Super** alone opens and closes it, as the left one does App Home.
  **Super+A** does the same on a keyboard without a right Super key.
- It is there in the plain look too, laid out by the same rules
  (`status-rules.c`).

The frame (`status-panel.c`, with `status-input.c` for the wheel, the touch pad
and the keys, and `status-frame.c` for the drawing) owns the place, the pages,
the scrolling, the focus and the keys. A page (`struct kwl_status_page_ops`,
`status-page.h`) only says what its panes hold and what a press of an item does;
the three top pages are in `status-top.c`, and the Wi-Fi page is in
`network.c`, with the network's state. While the Wi-Fi page shows it keeps the
radios scanning and reads the addresses again each second. A key typed on it is
wiped when its field or the page goes, by whatever way, and is in no log and in
no item's name.

The Bluetooth page is in `bluetooth-bar.c`. While it shows it watches the
devices. A press on a device connects it, or disconnects the one connected; the
row waits until the service answers, ten seconds at the longest, and a refusal
is said on the left. The switch is there only for a session that may turn the
controller on and off, and a controller that goes away takes the popup back to
Controls. Pairing is done in Settings, which the head opens.

The Power Mode page is in `power-menu.c`. Where the machine offers no choice of
mode it says so in place of the three. A machine without a battery says only
that it is plugged in, when it says so at all.

The Sound page is in `volume.c`, with the volume's state. It lists the sound
service's outputs on the left and its inputs on the right, and a press uses
that one; the check moves only when the service reports the new route. The
endpoints can be chosen without a sound device too, so that one given up can be
taken back. The left pane says why there is no sound, and that a choice could
not be asked for. No device's name goes into the log.

The Display page is in `status-display.c`, with the display's tile and the
brightness box of the first page; what it shows and changes of the displays it
asks of `displays-shell.c`, the side of the `kl_system_manager_v1` displays. It
lists the outputs that show something (a network display among them), and is
about the display the popup is on until another is chosen. The brightness of
the built-in panel is set as the slider is dragged and kept when it is let go;
the wheel keeps it a moment after its last step. A scale is chosen among the
steps the display offers, and where none can be, the page says why in the words
of Settings.

**Cloud Storage popup.** The "›" of the Cloud Storage tile, and the cloud pane
of the second page, open the popup (`cloud-bar.c`), the second level of the
cloud controls, in the glass look and the plain one; a press on the cloud icon opens
the system indicator's popup, as on every icon there. It shows the accounts (and a
button to sign in or to Settings when one needs it), the files that could not
be synced with the reason, the files being synced and the recent ones, and the
way to the cloud page of Settings. A failed file's page (with "Back") starts it
over, renames it, moves it to a local folder or discards the change; discarding
asks first, says what is lost, and is never done by Enter.

- How far the work has come is counted by `cloudsync`, which tells it at most
  once a second in the `work` of each account of its STATUS: a list of the
  service under way, and the files being sent and fetched. No screen works it
  out again, so the system indicator's popup, the Cloud Storage popup and the
  Cloud page of Settings say
  the same numbers. The whole of a list under way is the count of the items of
  the last list that was finished; without one no percent is said. The percent
  of the files is of bytes and does not go back while there is work. A check
  that ends within two seconds is not shown in the bar.
- The lists come from the daemon through the backend
  (`kl_backend_online_files_request` and `kl_backend_online_files_get`), which
  parses the replies on its own thread into bounded structures, so drawing
  never reads JSON or waits. They are asked when the popup opens and, while it
  is open, again after the daemon says something changed, at most once a
  second; a closed popup asks nothing. An unanswered request is shown as sync
  not running, with a way to start it.
- A file is named by its account and key, never by its row, so a press on a
  list that changed reaches only the file drawn there.
- When the screen is small, rows are left out from the recent list first, then
  the moving one, then the failed one (at least one stays); the rest are
  counted on a row that opens the list in Settings.
- The log names no file, address, folder or reason.

## Moving windows with the keyboard

The window keys act on the window in front of the desktop shown, and do what the buttons of its title bar do.

| Keys | What happens |
| --- | --- |
| Shift+Alt+Up | Maximize; once more, back to the place and size it had |
| Shift+Alt+Down | Minimize to the bar |
| Shift+Alt+Delete | Ask the window with the keyboard to close |
| Alt+F4 | The same |
| Super+Left, Super+Right | Put the window in the left or right half of the screen, where the arrangement's side by side has its two windows |

With `--single`, Shift+Alt+Up, Super+Left and Super+Right move no window.

Up and Down act on a sheet's parent; a dialog with a parent stays where it is. Close acts on the window that has the keyboard, so a sheet or a dialog closes alone. A fullscreen window stays fullscreen at Shift+Alt+Up (F11 and Super+Down leave it), and Shift+Alt+Down puts it away, still fullscreen when it comes back. These keys never reach the application, whether a window moved or not. Where the right Alt is AltGr (US International, French, Spanish and German layouts), only the left Alt counts. They work while the text field of a title bar has the keyboard, also with an input method on.

A window in a half remembers where it was and how large before its first half: Shift+Alt+Up twice, or dragging its title, gives that back. From one half Super with the other arrow goes straight to the other; the same arrow again goes on to the display beside, to its far half, when there is one. A window whose smallest size is wider than half the screen reaches past the middle, one with a largest size keeps to the outer edge, and a window of a fixed size or larger than the whole work area stays where it is. Arranging, resizing by the frame or carrying a window to another display ends the half; full screen and back keeps it, and a change of the screen's size places it in the new half.

Dragging a window by its title to the left or right side of the screen (within 8 pixels, below the bar) shows a pale frame where it would go, and letting go there puts it in that half; Shift+Alt+Up twice brings back the place and size from before the drag. Only the outer sides count: where another display continues, the window goes over to it. The bar still maximizes, and a window that can be in no half is simply put down.

## Screenshots

**Shift+Super+S** takes a picture of the whole screen. The compositor does it
itself, so it works in every application, and it captures what the display
shows: the windows, the system bar and any open popup.

| File | What it is |
| --- | --- |
| `~/Pictures/screenshot-YYYYMMDD-HHMMSS.png` | The screenshot, named by the local date and time. `~/Pictures` is made when it is missing. Without a `HOME`, the file goes to `/tmp` instead. A name that is taken is never written over: a second screenshot of the same second is `screenshot-YYYYMMDD-HHMMSS-2.png`, the next one `-3`, up to `-999` |
| `~/Pictures/screenshot-YYYYMMDD-HHMMSS-NAME.png` | With several displays, the picture of each display that extends the desktop, beside the file above (which is the display the system bar is on) and with the same date and time |
| `/tmp/keiland-screenshot.png` | A copy of the latest screenshot (the display the system bar is on), under a name that never changes. The next one replaces it |

The files have mode 0600, whatever the umask: a screenshot shows whatever was
on the screen, so only its owner can read it. To share one, change its mode or
copy it. The copy in `/tmp` is written under an unpredictable name and then
renamed, so that a file or a link another user left in `/tmp` is never written
through. If another user already owns a `/tmp/keiland-screenshot.png`, the
copy cannot replace it; only the log says so, and the file in `~/Pictures` is
not affected.

A notification tells how it went. "Screenshot saved" gives the file's name,
with its number if it has one; a click on it opens the picture in Image Viewer. "Screenshot not saved" gives the reason, for
example that the disk is full. Only the file in `~/Pictures` counts as saved: when it could not be written
but the copy in `/tmp` was, the notification still says "Screenshot not
saved", and adds where the copy is. The notification is posted after the
picture was taken, so it is not in the picture it speaks of. Like every
notification, it does not cover a full-screen window; it is then only in the
log of notifications, which **Super+N** opens, as do the notifications in the system indicator's popup.

There is no screenshot in these cases:

- **The lock screen and the login screen.** They take every key themselves,
  so the shortcut does nothing there.
- **The administrator's password dialog.** It takes every key while it is
  open, too.
- **A display whose images cannot be read back.** Some displays only let the
  GPU draw to them; the notification then says that the display cannot be
  captured.

With several displays, each display that shows its own part of the desktop
has a file and a notification of its own. The picture of the display the
system bar is on keeps the name above; each display that extends the desktop
adds its name, such as `screenshot-YYYYMMDD-HHMMSS-HDMI-A-1.png`, with every
character that is not a letter, a digit, `-`, `_` or `.` turned into `-`, and
`display-N` for a display that has no name. A name that is taken gets a number
after it, as above. The picture of such a display is its own size in pixels,
and there is no copy of it in `/tmp`. A display that mirrors the desktop shows
the same picture, so a mirror gives the one file. A display that is not drawn
with the next frame is copied at a later one.

A display that cannot be captured (its images cannot be read back), one that is
unplugged, turned into a mirror or given another mode before its picture was
taken, and one not drawn within 2 seconds of the first picture get a "Screenshot
not saved" notification that starts with the display's name, such as
`HDMI-A-1: ...`; the other displays keep their files.

## Screen recording

**Shift+Super+R**, or *Screen Recording* on the last page of the system
indicator's popup, opens a panel that asks what to record: the screen, one window or an
area, the system's sound (on at first), the microphone (off at first) and, for a picture
whose longer side is over 1920, its full resolution. *Start* counts three
seconds and records. The same key, the bar's recording mark or the popup's
*Screen Recording* tile ends it. Recording needs a hardware H.264 encoder; a
machine without one says that recording is not available.

For an *Area* the display that has the bar is darkened except the rectangle
(first the middle 60% of each side, then the last one of the session). Eight
marks resize it, a drag inside moves it, a drag outside draws a new one, and
the arrows move it by two pixels, by ten with Shift; its sides are even and
at least 128 pixels, and the size the file will have is written under it.
Nothing under the darkened display hears the pointer, a finger or the pen. The
area stays darkened for the count; while it is recorded, a red frame two
pixels outside it, on the sides away from the display's edges, shows what is
taken, and is not in the file. The range is remembered (`recording.range`: 0
the screen, 1 an area, 2 a window).

For a *Window* App Home and Wiseview are closed, the displays are dimmed but
the window under the pointer, which is framed in the accent, and a press (or a
touch) chooses it; on a sheet or a popup it chooses the window they belong to.
The panel names the window chosen, and *Start* waits for one whose picture is
at least 128 pixels a side. The count shows at the window's middle and nothing
is dimmed or framed while it is recorded.

### A window's picture

Only the window is recorded: its body with its sub-surfaces (no title bar,
shadow or rounded corners), its sheets (and the sheets hung under them) and
popups where they lie within it, and the cursor while the window has the
pointer. It is drawn again into an image of its own before the frame's pass
and copied from there into the grab, so that other windows, notifications, the
bar and the recording mark are never in the file; where the window is
translucent, the ground is one plain colour (light `#F2F3F5`, dark
`#1E1F22`), and the parts are drawn as opaque as the window's body whatever
the windows' opacity setting is. The size is the window's size in units times
its display's scale, rounded down to even pixels, at most the GPU's largest
image and 16384 a side, and stays for the whole file. A window that becomes
smaller, as a docked one does while the on-screen keyboard shows, is drawn at
the top left with the plain colour around it; one that becomes larger than at
the start, even by a pixel, or moves to a display of another scale, ends the
recording, as does a window that closes. A
window that is covered, minimized, on another desktop or under App Home is
recorded on and its client is told its frames were shown. Other applications'
notifications show as usual while a window is recorded.

The pointer's place can tell what is typed with it, as the keys of a dialog's
keypad or of the on-screen keyboard, which are not in the window's picture. So
the cursor is left out while a system dialog, App Home, Wiseview, the
application switcher, an open menu or panel, the pairing's window or the power
dialog shows, while the pointer is on the on-screen keyboard, and while a
secret is typed or the pointer was last placed during one (the places the log
keeps quiet about). A drag's icon is taken only when the recorded window's own
application drags; another application's drag shows as the plain arrow.

A new picture of a window is taken only when the picture would change: a
commit, a place or a size of the window's parts, or what it shows of the
pointer. The frames drawn for anything else (a dialog being typed into,
another window) add no picture, whose time would tell when a key was pressed;
the last picture is still written again once a second.

The panel's cover and frame while a window is chosen, and the window's count,
are drawn on every display, so that a window on any of them can be chosen.

The file is `~/Videos/recording-YYYYMMDD-HHMMSS.mp4` (`-2` to `-999` for a
taken name), mode 0600: H.264 pictures (BT.709, limited range), at most 30 a
second and shrunk to a longer side of 1920 unless the full resolution was
chosen, and one AAC track of the sound chosen. While nothing changes, the
last picture is written again once a second. It is written as an MP4 in
fragments of two seconds, synced every ten seconds, and made into an ordinary
MP4 at the end, so that a file whose writer died still plays up to its last
whole fragment.

### What ends a recording

| When | What happens | The notification adds |
| --- | --- | --- |
| The lock (by key, by time or by the lid) | stops when the lock is decided | The screen was locked. |
| A sleep | stops when the sleep begins; the sleep does not wait, and a file not yet ended is ended after the wake | The computer went to sleep. |
| A lock or a sleep during the count | the count is given up | nothing is said |
| Log out, power off, the session's end | the recorder is told to stop and is not waited for; one the session's cleanup kills leaves the fragmented file, which plays | nothing is said |
| The display gone, or of another size or angle | stops | The display changed. |
| A recorded window larger than at the start, or on a display of another scale | stops | The window changed its size. |
| A recorded window closed, or its client gone | stops | The window was closed. |
| The chosen window closed while its start waits for the display | nothing is recorded | Recording not started: The window was closed. |
| The GPU lost | stops | The graphics device was reset. |
| Under 1 GB free on the file's disk | warns once a recording, and goes on | |
| Under 300 MB free | stops | The disk is almost full. |
| Under 300 MB free at the start | no file is made | The disk is almost full. |
| The file cannot be written (the largest size of the file system, a full disk, an error) | cut to its last whole fragment | the reason |
| The file moved or renamed while recorded | written to its end | The file was moved or renamed while it was recorded. |
| The file removed while recorded | written to its end, and gone | The file was deleted while it was recorded. |

The first reason stays: a sleep that locks the session is told as a sleep, and
a person's stop that came first as the person's. A click on the notification
of a file kept under its name opens it in Video Player. The lock screen shows
none of it; the notification waits in the log. While pictures of the screen or
an area are taken, other applications' notifications go to the log without
showing, but urgent ones.

### While the picture stands still

In these cases the sound goes on and the last picture stays, so that nothing
typed shows in the file:

- the lock screen and the login screen;
- the administrator's password dialog and the security key's dialog, and the
  rest of a PIN's typing after one;
- a password field, or the network's passphrase field, typed into while the
  on-screen keyboard shows, whose lit keys would tell what is typed.

A window's picture holds no dialog of the desktop, so only the lock and login
screens, and a password field of the recorded window typed into while the
on-screen keyboard shows, make it stand still.

A password typed on a keyboard of keys shows only as dots in the field, and is
recorded as any picture.

### The processes

The compositor starts `/usr/libexec/keiland-recorder` for each recording with
one end of a `SOCK_STREAM` socket pair (`RECORD_SOCKET`), so that the encoder
and the disk never hold up the desktop. Both are of one build and speak the
messages of `userland/desktop/recorder/record-wire.h`:

| From | Message | Says |
| --- | --- | --- |
| compositor | `START` | the desktop's size, the longer side's limit, the rate, the sound, the GPU's identity |
| compositor | `PICTURE` | a slot holds a picture, and its time |
| compositor | `STOP` | the end, and its time |
| recorder | `SLOT`, `READY` | the slots (each with its descriptor) and the size recorded |
| recorder | `FREE` | a slot is the compositor's again |
| recorder | `STATUS` | once a second: the file's bytes and length, and the disk's free bytes |
| recorder | `DONE` | the end: an errno value, what is missing or moved, and the file's path |

The compositor copies a drawn frame into one of two images of its own (*grabs*)
in the frame's commands. A thread of its own turns a grab into NV12 on the
GPU, with its own command buffer and fence, straight into one of the
recorder's *slots*: memory of the encoder's device, or shared memory for a
software encoder. A slot is the compositor's from `READY` or `FREE` until it
sends it in `PICTURE`, and the recorder's from then until `FREE`.

Nothing that draws waits for the recording: with no grab or slot free a picture
is dropped (the change is taken by a later frame), the socket does not block,
and a recorder that lets sixteen messages wait is ended. Only a lost GPU and
the session's end wait, for the one conversion on the way. A recorder that does
not answer `START` with `READY` in ten seconds, or `STOP` with `DONE` in sixty
(counted again after a wake), is killed; its file stays as written. A
compositor that dies closes the socket, and the recorder ends the file, as it
does on `SIGTERM`. See `keiland-recorder(8)`.

## Remote Desktop

`/usr/bin/rdp` ([userland/desktop/rdp](../../userland/desktop/rdp/)) is the desktop's Remote Desktop Protocol client, on `librdp`. It is one process with two kinds of window: the window of the saved connections (`hosts-window.c`, presented with Vulkan like other applications) and up to eight connection windows (`session-window.c`, presented from shared memory: the remote picture, or libkeiland's widgets drawn on cards). `rdp [user@]host` opens a connection window only. The program ends with its last window.

Each connection has a worker thread (`rdp-client.c`) for the name lookup, TCP, TLS, the protocol and H.264 decoding. It talks to the windows with posts only: frames, and last of all the end with its first cause. Closing a window cancels the session, which wakes every wait (only the name lookup cannot be interrupted); the window's record stays until the end has arrived, and only then is the thread joined, so no post can name a freed session. After the last window has gone the program waits up to three seconds for the ends and exits. The interface never waits for the network, and the worker never waits for the user: a question ends the session with its reason, the window shows it as a card, and the answer starts a new session.

The screen of a connection the user chose arrives on the graphics channel. `librdp` puts the message's pieces together, expands it, applies its commands to the surfaces and the bitmap cache, decodes the bitmap codecs (uncompressed, ClearCodec, RemoteFX, Planar), and composes the mapped surfaces into one output that it hands to the app at the end of each frame. H.264 is the only codec the app decodes: the GPU's decoder is in `libmedia`, and `librdp` is also built into the terminal on other systems, so `librdp` asks the app to decode each surface's picture. The output and each surface are at most 8192 pixels a side, one message of the channel at most 16 MiB, and at most four H.264 decoders are open at once (the one used longest ago gives way). A server that does not agree to the graphics capabilities within 20 seconds ends the session.

A client that gives no `on_gfx_frame` (the terminal's RDP tab and DisplaySync TV) is not given a composed screen: it receives the H.264 stream of the whole desktop directly through `on_avc_frame`, decodes it, and acknowledges its frames itself.

The server's certificate is judged after the TLS handshake and before the user's name and password are sent (`librdp/rdp-tls.c`):

1. verified for the name by the system's authorities: accepted, whatever is remembered;
2. the remembered SHA-256 fingerprint: accepted;
3. nothing remembered: the card shows the fingerprint, and the user may remember it;
4. another fingerprint remembered: the card warns, and its default is not to connect.

The files are in `~/.config/keiland/`, mode 0600, each written anew and renamed over the old one: `rdp-hosts` (the saved connections) and `rdp-known-hosts` (a line `host:port sha256:<64 hexadecimal digits>` a server). When `rdp-known-hosts` is there but cannot be used, nothing is sent. `rdpd --fingerprint` shows the server's side of the comparison.

Passwords are not saved: the desktop has no store of secrets for its applications to share yet. A connection window keeps its password only across a certificate prompt, erases it on every other session end, once frames arrive, and when the window closes, and none is taken on the command line (`--password-stdin`) or written to a log.

Every verified connection follows a fixed order: TLS handshake, certificate verification (`rdp_tls_judge`), CredSSP NLA (when negotiated), and then MCS. No NTLM message or credential is sent until the certificate is verified or explicitly trusted. Within `librdp`, `credssp-client.c` drives the CredSSP v5+ client state machine (verifying the server's public-key binding hash in constant time before sending `TSCredentials`), while `ntlm.c` provides the shared NTLMv2 message codecs, key derivation, and message sealing/unsealing used by both client and server. If the server selects plain TLS without NLA, the client still verifies that the MCS Connect-Response echoes the offered protocols to detect negotiation tampering.

| Shared part | Where | Used by |
| --- | --- | --- |
| The list of saved connections and `[domain\]user@host:port` | `apps/terminal/common/rdp-hosts.c` | `rdp`, the terminal |
| The remembered certificates' file format, without I/O | `librdp/rdp-known.[ch]` | `rdp`, the terminal |
| TLS and the judgement of the certificate | `librdp/rdp-tls.[ch]` | `rdp`, the terminal, DisplaySync TV |
| The session thread | `rdp/rdp-client.c` | `rdp`, DisplaySync TV (which does not check: it connects with a user made for that one connection) |

The terminal's RDP tab (`apps/terminal/common/rdp-thread.c`, `ssh-thread.c`) probes the server's TLS certificate on the launch screen before recalling or asking for a password, stores accepted fingerprints in `rdp/known_hosts`, refuses a changed certificate, and verifies the accepted pin again in its worker thread (DisplaySync target mode skips the certificate judgement). The clients' tables from evdev keys to scancodes (`rdp/input.c`, the terminal's `rdp-tab.c`) are separate and hold the same rows.

## Login, sessions and the lock screen on zedBSD

On zedBSD the graphical login and the sessions are run by `sessiond`
([userland/desktop/sessiond](../../userland/desktop/sessiond/)), a small
daemon that runs as root and is started by init in place of the console
getty. It is the only part of the desktop that holds privilege; it has every
password, PIN and security key checked by `/usr/sbin/passkey`
([Login authentication](security.md#login-authentication)). Linux and FreeBSD keep their own display managers and session
services; the backend talks to them instead.

### The greeter

The greeter is not a separate program. It is the Keiland compositor
(`/usr/bin/wayland`) started with `--greeter`, so the login screen looks and
behaves like the desktop.

The card on the login screen has a row for each account. Nothing on the card
that takes a press lies outside the screen or under Restart and Shut Down. On a
small screen the card first moves the keypad beside the field, or leaves out the
avatar. If it still does not fit, it shows fewer rows, at least two, around the
selected account, with a mark at their right that says more accounts are there.
A press on a row, or Up, Down and Tab, brings the others.

sessiond starts the greeter like this:

1. It creates a socket pair and forks.
2. The child starts its own session (`setsid`). It drops to the `_greeter`
   account (`initgroups`, then `setgid`, then `setuid`; the home is
   `/var/empty`, the shell `nologin`). It closes every descriptor of
   sessiond's except its end of the socket pair, which becomes descriptor 3.
   It sets a minimal environment (`USER`, `HOME`, `PATH`) and executes
   `/usr/bin/wayland --greeter --auth-fd=3`.
3. The greeter draws the login screen and talks to sessiond on descriptor 3,
   one line per request:

   | Request | Answer |
   | --- | --- |
   | `READY` | `GO` once nothing else holds the display |
   | `STYLES name` | `STYLES password[ pin\|secure-pin][ fido2]`: the ways the account can log in now; an account without a password is told `STYLES recovery[ pin\|secure-pin][ fido2]`, its recovery code first and never the password. A Secure PIN is told as `secure-pin` (its request is still `AUTH name pin`), and the PIN is left out while it may not be tried |
   | `AUTH name style`, then the secret on the next line (for `recovery`, the code) | `TOUCH` while a security key waits to be touched, then `OK`, or `FAIL reason` after a delay |
   | `KEYOWNER` | `KEYOWNER user=NAME key-pin=0\|1 key-touch=0\|1 card=0\|1`: whose the security key there is, and what its sign-in asks; or `KEYOWNER reason`, passkey's own word. At most one a second |
   | `CANCEL` | stops a security key attempt under way (its answer is `FAIL timeout`) |
   | `LOCKED` | none. Said once, after `OK` only, when the person asks for a lock while the session is starting (Super+L, the lid, a sleep): sessiond has the session start locked |
   | `POWER poweroff` / `POWER reboot` | `OK`, then the machine ends; `ERROR` when init could not be asked |

   For `POWER poweroff` and `POWER reboot` sessiond starts no program: it asks
   init on its control socket, waiting 3 seconds at most, and when that fails
   sends init the signal that asks the same (`SIGUSR1` for power off, `SIGINT`
   for restart), so a machine whose disk is gone can still be turned off. Once
   init has answered on its socket that it scheduled a request, sessiond sends
   nothing more and answers `OK`; when only the signal could be sent, it asks
   again at the next request. It answers `ERROR busy` while it is stopping
   itself. A session's `POWER` request is answered the same way, or
   `FAIL wheel` for a user who is neither root nor in `wheel`.

   Membership of `wheel` is read from the group file at each request. When the
   disk that holds the file is gone (`ENXIO` or `EIO`), the answer read as the
   session started is used, unless a read since then showed the user removed;
   the compositor likewise keeps offering the power actions it last offered.
   This is for `POWER` alone: `SERVICE`, the admin actions and `sudo` take a
   file they cannot read as no.

   Anything else is answered `ERROR`, and a request that comes while another
   is answered (but `CANCEL`) is answered `ERROR busy`. The line after `AUTH`
   is always the secret, never a request.

The reason of a `FAIL` to `AUTH`, and to the lock screen's `UNLOCK`, is made
from passkey's own ([the request](security.md#the-request)):

| `FAIL` | passkey's reason |
| --- | --- |
| `bad-secret` | `bad-secret`, `no-such-user`, `not-enrolled`, `bad-key-pin`, `pin-policy`, and any word not in this table |
| `locked` | `locked-account`, `key-locked`, `key-replug` |
| `device` | `device`, `no-pin`, `not-allowed`, `pin-set` |
| `chip-gone` | `chip-gone`, `chip-changed`, `chip-locked`, `chip-owned`; or none, when sessiond keeps the PIN away and does not ask passkey |
| `timeout` | `timeout`, `canceled`; or none, when sessiond stopped passkey |
| `style-off`, `no-key`, `many-keys`, `cloned`, `pin-required`, `busy`, `bad-request`, and an enrolment's `chip-none`, `chip-unfit`, `changed-meanwhile` | the same word |
| `internal` | `internal`; or none, when passkey ended by itself or is not there |
| `pin-off` | `pin-off`; or none, when sessiond has turned the PIN off and does not ask passkey |
| `pin-wait` | `pin-off`, of an account without a password: its PIN waits for its next try; told at once and not counted |

A Secure PIN that the chip did not judge (`chip-gone`, `device` or `busy`) is
not counted and is told without a delay
([The Secure PIN](security.md#the-secure-pin)).

The session's other requests about the PIN and the keys (below) are told
passkey's own word.

The greeter has no privilege. It cannot read `/etc/shadow`, `/etc/passkey` or
any user's home directory, and it is not given the security keys' device
nodes; it only passes what the user typed to sessiond.

### Checking a password, a PIN or a security key

sessiond does not check credentials itself. It runs `/usr/sbin/passkey` for every
attempt and keeps the failure counts in memory
([Login authentication](security.md#login-authentication)). For a password,
passkey uses the same routine as the console `login`
([verify.c](../../userland/base/login/verify.c)):

1. Look the account up in `/etc/passwd`, then its hash in `/etc/shadow`
   (readable only by root).
2. A hash starting with `!` or `*` is a locked account and takes no password
   (`*passkey`, an account without a password, takes none either).
   An empty hash takes only an empty password.
3. Otherwise hash the password with `crypt()` and the stored salt (SHA-512
   crypt), and compare.
4. Erase the password, whatever the answer.

After a wrong password, PIN or key the answer waits: 2 seconds, doubling after
every three failures in a row, up to 16 seconds. Five wrong PINs in a row turn
the PIN off until the next password or security key login; the PIN of an
account without a password waits instead
([Failure counts and delays](security.md#failure-counts-and-delays)). Every success and
failure is logged to syslog, and no secret is ever written anywhere.

### Starting the session

After `OK`, sessiond starts the user's session as that user: another
compositor with a control socket pair as descriptor 3. The greeter keeps the
screen ("Starting session") until the new compositor says `READY`; then
sessiond has the greeter give the display back and end. The text console is
never shown in between. sessiond goes on opening the input devices the two
compositors ask for while it waits for these, and does not wait for the
greeter's process to end.

The session compositor uses its control socket for its requests. Those about
signing in, and two others:

| Request | Meaning |
| --- | --- |
| `UNLOCK style`, then the secret on the next line | The lock screen: check the session user's password, PIN, security key or recovery code, as at login. The user is the session's, not a name the compositor sends. |
| `STYLES` | The ways the session user can unlock now, as the greeter's `STYLES` (`secure-pin` for a Secure PIN, unlocked with `UNLOCK pin`). |
| `KEYOWNER` | As the greeter's, for the session user's keys only. |
| `CANCEL` | Stop a security key attempt under way. |
| `ENROLLED` | The session user's PIN and security keys, without secrets (Settings' Users and Sign-in pages). |
| `ENROLL pin` / `ENROLL fido2 label`, then the current password and the new PIN or the key's PIN on the next lines | Set the PIN or register a security key for the session user. |
| `REMOVE pin` / `REMOVE fido2 id`, then the current password on the next line | Remove the PIN or a security key of the session user. |
| `SETOPTIONS key-pin key-touch` (each 0 or 1), then the current password on the next line | Choose whether a sign-in with a key asks the key's PIN, and an unlock its touch. |
| `SETMETHODS methods` (`password,pin,fido2` or part of it), then the current password on the next line | Choose the sign-in methods of the login and lock screens. |
| `CHANGE origin what`, `CONFIRM id style`, `GIVE id pin\|account`, `CHANGE CANCEL` | A change of the PIN that sessiond keeps and has confirmed ([Changing the PIN from the desktop](security.md#changing-the-pin-from-the-desktop)). |
| `KEYINFO` | What key is there: `KEYINFO count=N`, and for one key its name, whether it has a PIN, the tries left and the PIN's fewest characters. |
| `KEYPIN set`, then the new PIN on the next line / `KEYPIN change`, then the key's PIN and the new one | Set or change the key's own PIN. |
| `KEYRESET`, then the current password on the next line | Reset the key: `REPLUG` while it is to be plugged in again, `TOUCH`, then `OK removed=N`. |
| `LOGOUT` | End the session and hand the display to a new greeter. |
| `LOCK` (sent by sessiond, before `GO`) | The session is to lock at once: the person asked for it on the login screen, or the session that crashed was locked. |
| `SERVICE name on\|off\|status` | A system service the Sharing page controls (sshd only; root or wheel). |

The socket pairs are created by sessiond when it starts each process. No
socket that another process could connect to exists.

### The lock screen

The lock screen is drawn by the user's own compositor, which runs as the user.
It sends what the user typed to sessiond with `UNLOCK`, so the compositor
never sees a password hash, a PIN hash or a key's stored public key. Settings'
Sign-in page changes the PIN and registers security keys through the
compositor's system extension, which passes the requests to sessiond on the
same control socket; for the PIN, Settings sends no secret
([Changing the PIN from the desktop](security.md#changing-the-pin-from-the-desktop)).

The desktop's on-screen keyboard does not open on the login screen and the lock
screen; they have a keypad of their own under the field (`lock-keypad.c`). It
always shows for a PIN. For the password, which starts on the letters and
reaches every printable ASCII character, it shows by itself only where the seat
has a touch screen and no keyboard. With a keyboard, a finger on the field
brings it and the next key typed takes it away. A keyboard here is a device
with letter keys: a tablet's volume or brightness buttons are read, and
clients get a `wl_keyboard` for them, but they do not count as one. Clients get
a `wl_keyboard` wherever there is a touch screen too, since the desktop's
on-screen keyboard sends its letters, Enter and Delete as that keyboard's keys.

## Image Viewer reading images

Image Viewer decodes no image itself: `keiland-preview` does, in its own
process (see [security](security.md), "The picture reader's process"), and the
window never waits for it. There is no worker thread. At most one such child
runs at a time (`userland/desktop/imageview/load.c`); the window's loop looks
at it from its ticks, and once it has ended copies the pixels at most 8 MiB at
a look. The one read is an opened file, a neighbour read ahead, or an image
gone to.

Going to a neighbour already held shows it at once. Going to another image
leaves the one shown where it is and wants the new one:

- With nothing being read, or a read ahead of another image, that image is
  read; a read ahead of that very image goes on, to be shown.
- Asked again while one is being read to be shown, only the place wanted
  changes. The image being read is finished and shown, and then the one wanted
  last is read, so holding a key shows images on the way without falling
  behind after the key is let go.
- One that has been read for 300 ms and is no longer wanted is given up for
  the one wanted, and from then the window says "Opening…" until the wanted
  image is shown.
- Going back to the image shown, opening or closing a file, and reading the
  folder again end the wait.

The next and previous images count from the one wanted. A swipe to an image
that is not held slides the one shown back, and the image follows when it is
read. A slideshow waits for the image being read and shows each for its time
from when it appears. While an image is on its way, moving to the trash,
setting the wallpaper, Open With and copying do nothing, since the image shown
may not be the one meant.

## Files reading folders

Files never reads a folder on the thread that draws its window: a slow disk or
a mount that stops answering would freeze every tab. Each reading, and the check
made every two seconds for changes from outside, is a job on a small pool of
threads (`userland/desktop/files/work.c`, `read.c`); jobs waiting on one mount
are limited so that it cannot take every thread. A job works only on its own
copy of the path and builds its own listing, which the window thread takes once
the job ends; a job that is no longer wanted, because the tab went elsewhere or
closed, is dropped and its result freed. Opening a folder waits up to 100 ms, so
a folder that answers appears at once; the window stays usable meanwhile, and a
folder found to be slow is not waited for again when it is read once more.

A slower folder shows its names, in the names' order, as soon as the job has
read them, with "loading..." after the count; the sizes, times and owners fill
in as the job asks each item, and the chosen sort is applied once, when all are
there. An item without its figures yet shows none, asks for no thumbnail and is
not read for a preview; opening such a file selects it and opens it once the
folder is listed, since what opens it depends on its kind. Until the names come,
the window shows "Loading..." after 300 ms and, after ten seconds, that it is
still waiting. A mount whose server does not answer is told apart from a folder
that cannot be opened. A folder already shown keeps its old items until the new
reading is complete, and the desktop never shows a reading part way.

A copy, a move, a removal or a move to the Trash is planned and carried out on
one more thread, in a pool of its own, so that a long operation takes none of
the readings' threads (`task-run.c`). One operation runs at a time, in the order
asked. While its thread works, only that thread touches the operation; the
window draws the progress the thread copies out under the pool's lock, and a
press of the cancel button asks it to stop, which it does once the file system
call it is in returns. Closing the window stops every operation and waits, so
that an item being replaced is put back before the program ends. What undo needs
to know from the file system (whether a copy has a Trash to be moved to) is asked
by that thread too.

## What a drop does in Files

A drop without a key held moves the items within a file system and copies them
to another one. A move chosen from the drop's menu ("Move Here") always moves,
across file systems by a copy and then the removal of what was copied. With
nothing chosen the drop is `FM_TASK_DROP`. The window decides as far as the
names of the mounts tell (`fm_mounts_same`, asked of the first item): different
mounts, one of them a server's, make a copy. Otherwise the task's plan first
compares the file system of every item with that of the folder it goes into,
through a link too, and turns into a copy of all of them when any differs, or
cannot be looked at for another reason than being gone. The log and the Undo
history name what the operation became.

Replacing an item for good (a disk with no Trash, confirmed by the user), for a
drop as for a paste or "Move To", keeps the new content at the source or at the
name at every step (`task.c`):

1. The new item is copied to a hidden name beside the old one, each file synced.
2. The folders of the copy, and the folder holding it, are synced.
3. The old item is renamed to a second hidden name.
4. The copy is renamed to the item's name; on a failure or a cancel before this,
   the old item is put back.
5. The folder is synced.
6. The old item is deleted.
7. A move only: the source, unchanged since its copy began, is removed.

A cancel once the new item has the name (from step 5 on) still finishes step 6,
so no old item stays under a hidden name; it removes no source. The thread of
the operation does this, and the window does not wait for it.

A step that fails stops the ones after it. A move within one file system needs
no copy: the source is renamed to the name at step 4 and is never under a hidden
name. A copy that never takes the name is removed, only what the task itself
made, so what another program put into its folder stays.

## What a deletion does at a mount in Files

No removal of `task.c` enters what is mounted in a folder (a server, a cloud
folder, a disk). An item whose `st_dev` differs from that of the folder it is in
is a mount: a deletion, the emptying of the Trash and the deletion of a replaced
folder do not walk into it, tell it as `EBUSY`, and keep it and the folders above
it. A move that has to copy copies what is in the mount too, but removes nothing
there and tells the mount the same way. A move does not merge a mount into a
folder of its name. This holds for a mount chosen itself as well; what is inside
a mount, chosen by itself, is removed as anywhere else, and a link to a mount is
only unlinked. A bind mount of the same file system has the same `st_dev` and is
not told apart.

The task also counts these failures apart from other `EBUSY` ones (`mount_count`,
`error_mount`), so that the message says which item is on another disk and that
it was not deleted or is still in its old place, with how many more there are.
When other things failed too, the message is the general one, with this reason
when the first failure was a mount.

## Files and cloud storage badges

Files (`userland/desktop/files/`) watches the `cloud` sync daemon asynchronously
through `libonline`'s `ol_watch` (`userland/desktop/files/cloud.c`). When the
daemon is not running, Files shows no cloud entries and draws identically to a
build without cloud integration.

When `cloudsync` is active, mounted cloud folders are listed in the sidebar's
Cloud group, between Devices and Locations, in the daemon's order (omitted from
the system mounts list so they are not duplicated); with no mounted folder the
group and its title are not shown. A row shows its account's state from the
daemon's status: the syncing mark while there is something to send or fetch,
the failed mark when the account needs attention, and quiet text when it is
offline or turned off. The row's context menu offers Sync Details..., which
opens the Cloud page of Settings. `MARKS` and `FRONT` updates are exchanged
while a cloud folder is open (`MARKS` rate-limited to once per second, `FRONT`
every 45 seconds).
Per-item badges follow priority `FAILED > MOVING > AWAY`, where `AWAY` is
computed from `lstat` metadata alone (`S_ISREG`, `st_size > 0`, `st_blocks == 0`).
Thumbnails, content sniffing, Quick Look previews, and Get Info skip opening
`AWAY` files and rely on filename extensions (showing previously cached
thumbnails when size and modification time match); the preview pane displays a
**Download Now** button for `AWAY` files.
The context menu of a folder inside a cloud folder, other than an account's
top folder, always offers **Download Now** and **Free Up Space on This
Computer**, without looking inside it; the daemon does the walking, and Files
sums the `FREE` replies of one selection and says once, after the last one,
that some files were kept or that nothing there took up space.

## Files and servers

Files follows Remote Files' daemon (`remote`) through a second `ol_watch`
(`userland/desktop/files/servers.c`), apart from the cloud's so that neither
holds the other back; `cloud.c`'s begin, tick and end drive both. While the
daemon runs and has registrations, the sidebar has a Servers group after Cloud
and before Locations, one row a registration in the daemon's order, under the
name the user gave it; a mounted server is not listed again under Locations.
Without a registration or without the daemon the group and its title are not
shown. A row is quiet while the server is not mounted, and then takes no drop.
Its right end shows the failed mark for a failed connection, a question or
blocked changes, else the syncing mark while connecting or while changes wait
to be sent; a mounted server that is offline is quiet with no mark.

The daemon's list of mounts (`MOUNTS`) is put into the table of mounts
(`mounts.c`) before the sidebar is filled, so a mounted server counts as
served by another machine from that moment, before the desktop's next answer
lists it, and no place, favorite or row asks its file system anything.
`fm_mounts_server` judges, by the text of the path alone, whether a path is in
a server's mount and whether that mount takes changes (only when the daemon
says `writable`); a path it cannot judge, one with `.` or `..`, one inside a
deeper mount, or any path before the desktop's first answer, is not a
server's.

A row asks through `app->server_act`, which only `servers.c` sets. Pressing a
server that is not mounted sends `CONNECT` when it is off, and opens its folder
once it is mounted only while the same tab still shows the same place; a
failure, a question or an offline one starts `remotefiles`, whose window
answers them. A mounted server has an eject button and `Disconnect` in its
menu. `DISCONNECT` asks (`how: "ask"`), so a server with files open stays
connected and Files says so. A server with changes not on the server yet
(`pending` or `blocked` in the status, or `pending` in the answer) is not
disconnected: `remotefiles` is started, where the user decides what becomes of
them.

A server has no trash, so `fm_action_trash_paths` (the Delete key, the menus
and a drop on the Trash) splits the items: a cloud's go to the service's
trash, a mounted server's are asked about and deleted for good
(`FM_DIALOG_DELETE_SERVER`, then an ordinary delete task), the rest go to a
trash of this computer. A server's item is deleted only when the daemon said
`writable` for its mount and only for an item inside it, and the answer is
taken again when the question is answered, so a server gone or turned read
only while it was asked loses nothing; a read-only one and the mount itself
are refused without a question. Anything that cannot be judged is not a
server's and goes to a trash, never to deletion; `fm_mounts_served`, which
takes the doubt the other way, is not used for this. The delete task itself
never goes into a mount (see "What a deletion does at a mount in Files").

## Related documents

- [Kernel, HAL and driver boundaries](kernel-and-hal.md)
- [Graphics and Wayland architecture](graphics-and-wayland.md): GPU capability handles, WSI, and `/usr/bin/wayland` modes
- [Session management and graphical login](session-management.md): `sessiond`, greeter, and console fallback
- [Audio architecture and sound subsystem](audio.md): `audiod`, shared memory rings, and how applications reach it through `kl_audio_*`
- [libkeiland's platform layers](../../apps/libkeiland/README.md): Windows, Android
  and ordinary Wayland on Linux, and what each of them stubs
- [The Browser App on Linux](../../apps/browser/linux/README.md): libkeiland's Linux
  layer and the browser, built on a development machine
- [Keiland on Linux](../../apps/keiland/linux/README.md) and
  [on FreeBSD](../../apps/keiland/freebsd/README.md): build and launch

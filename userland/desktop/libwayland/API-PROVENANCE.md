# Wayland public interface provenance

These headers and `userland/desktop/libwayland/` implement an independent selected
Wayland client ABI. No upstream client/server C implementation, scanner output,
libffi, or Linux dma-buf implementation is incorporated.

Wire opcodes, signatures, object versions and interface layouts were checked
against the following pinned primary interface descriptions on 2026-09-13:

| Description | Revision | SHA-256 |
| --- | --- | --- |
| [Wayland core protocol](https://gitlab.freedesktop.org/wayland/wayland/-/raw/1.23.1/protocol/wayland.xml) | Wayland 1.23.1 | `0c371e9c31f8178008a7ddecf431cbe12ec4b29ef7714803ecd3e20af925e7ed` |
| [xdg-shell protocol](https://gitlab.freedesktop.org/wayland/wayland-protocols/-/raw/1.36/stable/xdg-shell/xdg-shell.xml) | wayland-protocols 1.36 | `454c96a942bfd7b21acdceb74d189cee85858afb7e7d2274964c94f13616f69f` |
| primary-selection-unstable-v1.xml (`unstable/primary-selection/`, the Debian package wayland-protocols 1.44-1 on the build host, 2026-09-28) | wayland-protocols 1.44 | `d568482ba84df6e531698b1f531810860995ca24d69495427fe43aee6017f52c` |
| tablet-unstable-v2.xml (`unstable/tablet/`, the same Debian package, 2026-09-28) | wayland-protocols 1.44 | `db291b574adb2d42d27f3d01a77723bb3350a7a32e6d33de16513521b42294a9` |
| text-input-unstable-v3.xml (`unstable/text-input/`, the same Debian package, 2026-09-29; interface version 1) | wayland-protocols 1.44 | `49048087a67011a8840bca889cd2b0ba374382be1ed54ec98adf7837fdca1982` |
| xdg-activation-v1.xml (`staging/xdg-activation/`, the Debian package wayland-protocols 1.44-1 on the build host, 2026-10-05; interface version 1; the client side is libwayland's private `xdg-activation-v1-client-protocol.h`, reached through libkeiland's kl_activation_* and kl_instance_*, and the compositor's activation.c) | wayland-protocols 1.44 | `d8418be2d5738d50aff788bef1c7574f33f26659aa045447ff2ef9b78c58fe01` |
| content-type-v1.xml (`staging/content-type/`, the Debian package wayland-protocols 1.44-1 on the build host, 2026-10-06; interface version 1; the client side is libwayland's private `content-type-v1-client-protocol.h`, reached through libkeiland's kl_window_set_content_type, and the compositor's content-type.c; ws122-p005b) | wayland-protocols 1.44 | `203d17a26baa2ab4a8c2c9cb737c953fa3263c73a0a8aa6e552a41b3eac2196d` |
| fractional-scale-v1.xml (`staging/fractional-scale/`, the Debian package wayland-protocols 1.44-1 on the build host, 2026-11-23; interface version 1; the client side is libwayland's private `fractional-scale-v1-client-protocol.h`, reached through libkeiland, and the compositor's `surface-outputs.c`; the same bytes are in the wayland-protocols 1.49 release archive the GTK port builds with) | wayland-protocols 1.44 | `5941de5d28f427ecdadddc8623a6f6af0a30b0ab4726847236ba7a7652b81316` |
| viewporter.xml (`stable/viewporter/`, the same Debian package, 2026-11-23; interface version 1; the client side is libwayland's private `viewporter-client-protocol.h`, reached through libkeiland, and the compositor's `viewport.c`; the same bytes are in the wayland-protocols 1.49 release archive) | wayland-protocols 1.44 | `dcb12279a03746301fe490aaed4b38a403485a925abfce2ccfceb644e104fe71` |
| xdg-output-unstable-v1.xml (`unstable/xdg-output/`, the same Debian package, 2026-11-23; interface version 3; the compositor's `protocol.c` alone, no client header: GTK generates its own code from the same XML) | wayland-protocols 1.44 | `363d547c3eefe8959160cac903ff90b311d4b183005557d73640d9df2cfd7f79` |
| [input-method-unstable-v2.xml](https://gitlab.freedesktop.org/wlroots/wlroots/-/raw/a047c2a33ff7724a476892cc4fe5dcb803607ef5/protocol/input-method-unstable-v2.xml) (MIT) | wlroots 0.19.2 (`a047c2a33ff7724a476892cc4fe5dcb803607ef5`) | `99414dbad9458e71aa1fa01bc45f94ca6685787bfcb4d98948f72c1b45b60703` |
| [virtual-keyboard-unstable-v1.xml](https://gitlab.freedesktop.org/wlroots/wlroots/-/raw/a047c2a33ff7724a476892cc4fe5dcb803607ef5/protocol/virtual-keyboard-unstable-v1.xml) (MIT) | wlroots 0.19.2 (`a047c2a33ff7724a476892cc4fe5dcb803607ef5`) | `7ad7870003ecd592cae47dc19d277a609b7f18fd7b7be012623cf3225a7294f5` |

The [client ABI](https://gitlab.freedesktop.org/wayland/wayland/-/blob/1.23.1/src/wayland-client-core.h),
[client API contract](https://wayland.freedesktop.org/docs/html/apb.html), and
[wire format](https://wayland.freedesktop.org/docs/book/Protocol.html) supplied
behavioral/interface facts. The maintained finite C descriptions and wrappers
are independently expressed source, with no production generator.

Selected wire descriptions (the `*_interface` tables): wl_display, wl_registry,
wl_callback, wl_region, wl_buffer, wl_shm, wl_shm_pool, wl_subcompositor and
wl_subsurface v1; wl_compositor, wl_surface and wl_output v4; wl_seat, wl_pointer,
wl_keyboard and wl_touch v5; xdg_wm_base, xdg_surface and xdg_toplevel v6;
xdg_positioner and xdg_popup v3 (`protocol.c`). wl_subcompositor/wl_subsurface
(`subsurface-protocol.c`): requests destroy and get_subsurface `noo`; destroy,
set_position `ii`, place_above `o`, place_below `o`, set_sync, set_desync; no
events; checked against the pinned Wayland 1.23.1 description.
wl_data_device_manager/wl_data_source/wl_data_device/wl_data_offer are v3
(`data-device-protocol.c`; the requests, events, `since` versions and dnd_action
values of the same pinned description); their events reach listeners through
the generic dispatch, and wl_data_device.data_offer creates the server's
wl_data_offer. This library does not claim a complete Wayland SDK. It does not
supply wl_egl_window (the separate libwayland-egl does), a public server library,
or libffi; a listener of an interface without a typed dispatch table in
`event.c` is called through a generic path that passes each argument as one
machine word.

Input interfaces (added for WS031 p013) were checked against the same pinned
Wayland 1.23.1 description and client ABI: wl_seat requests get_pointer (0),
get_keyboard (1), get_touch (2), release (3, since 5) and events capabilities
(0), name (1, since 2); wl_pointer requests set_cursor (0, `u?oii`), release
(1, since 3) and events enter (`uoff`), leave (`uo`), motion (`uff`), button
(`uuuu`), axis (`uuf`), frame, axis_source (`u`), axis_stop (`uu`) and
axis_discrete (`ui`), the last four since 5; wl_keyboard request release (0,
since 3) and events keymap (`uhu`), enter (`uoa`), leave (`uo`), key (`uuuu`),
modifiers (`uuuuu`) and repeat_info (`ii`, since 4). The described versions stop
at 5: pointer axis_value120/axis_relative_direction (v8/v9) and keyboard v10 key
repetition are not described. wl_touch v5 (WS079 p013, touch-protocol.c) follows
the same pinned description: request release (0, since 3) and events down
(`uuoiff`), up (`uui`), motion (`uiff`), frame and cancel; shape and orientation
(since 6) are not described, and get_touch has the upstream wrapper `wl_seat_get_touch`. The public names, signatures, listener member order (including the
never-invoked v8/v9 pointer members) and enum values follow the upstream client
header; no upstream code or scanner output was copied. The xdg-shell seat
arguments now use `struct wl_seat *` as upstream declares them. Custom event interfaces use `wl_proxy_add_dispatcher`; selected interface
listeners have typed independent dispatch code. Extension arrays, strings,
objects, scalar/fixed values and fd arguments use the standard wire format.
A server-created new_id event object is made when the event's description names
its interface (wl_data_device.data_offer, for example); an event that names none,
or an identity outside the server's range or already in use, is a protocol error
and the object is never synthesized. The fd count per outgoing
message is limited by zedBSD's existing SCM_RIGHTS maximum of eight.

The zedBSD-original `kl_gpu_buffer_v1` factory is version 4 (versions 2 and 3
add the requests `set_acquire_fence` and `set_alpha`). Version 4 adds the
factory's first event, opcode 0 `overlay_caps` with signature `4uuuuuu`:
formats, flags and the largest source and destination of the compositor's
overlay plane, delivered to `struct kl_gpu_buffer_v1_listener` by typed
dispatch code in `event.c`. Request opcode 0 destroys
the factory. Opcode 1 has signature `nha`: a new wl_buffer, one SCM_RIGHTS fd,
and a metadata array. The fd has no in-band placeholder word. Metadata is an
opaque versioned GPU descriptor verified by the server against the immutable
kernel resource record; the client transport neither interprets nor trusts it.
The application uses ordinary Wayland and Vulkan interfaces; only the WSI and
compositor use this factory. No linux-dmabuf-v1 interface is advertised. Its client header is not public: it lives with libwayland
(`userland/desktop/libwayland/keiland-gpu-buffer-v1-client-protocol.h`), and only
libwayland and libvulkan's WSI include it. Other clients of the desktop's compositor that need
the compositor's own extension use libkeiland (`<keiland.h>`).

xdg-shell version 3 (added for WS035 p076) was checked against the same pinned
wayland-protocols 1.36 description: xdg_positioner requests set_reactive (7,
``), set_parent_size (8, `ii`) and set_parent_configure (9, `u`), and
xdg_popup request reposition (2, `ou`) and event repositioned (2, `u`), all
since 3. Version 2 adds only the tiled toplevel states (enum values). The
wrappers, the `repositioned` listener member and the `_SINCE_VERSION` names
follow the upstream client header; no scanner output was copied.

xdg-shell version 5 and version 6 were checked against the same pinned
wayland-protocols 1.36 description: version 5 adds the xdg_toplevel event
wm_capabilities (3, `a`, values window_menu 1, maximize 2, fullscreen 3 and
minimize 4) and version 6 adds the toplevel state suspended (9).  Neither
version adds anything to xdg_positioner or xdg_popup, which stay at 3.  The
`wm_capabilities` listener member and the enum and `_SINCE_VERSION` names
follow the upstream client header; no scanner output was copied.

The primary selection (added for WS035 p100) was checked against the pinned
primary-selection-unstable-v1 description: zwp_primary_selection_device_manager_v1
v1 requests create_source (`n`), get_device (`no`), destroy; zwp_primary_selection_device_v1
requests set_selection (`?ou`), destroy and events data_offer (`n`), selection (`?o`);
zwp_primary_selection_offer_v1 requests receive (`sh`), destroy and event offer (`s`);
zwp_primary_selection_source_v1 requests offer (`s`), destroy and events send (`sh`),
cancelled.  The header `wayland/primary-selection-unstable-v1-client-protocol.h`
follows the upstream client header's names; its events reach listeners through the
generic dispatch.

The tablet protocol (added for WS079 p003) was checked against the pinned
tablet-unstable-v2 description, version 1: zwp_tablet_manager_v2 requests
get_tablet_seat (`no`), destroy; zwp_tablet_seat_v2 request destroy and events
tablet_added (`n`), tool_added (`n`), pad_added (`n`); zwp_tablet_tool_v2 requests
set_cursor (`u?oii`), destroy and events type (`u`), hardware_serial (`uu`),
hardware_id_wacom (`uu`), capability (`u`), done, removed, proximity_in (`uoo`),
proximity_out, down (`u`), up, motion (`ff`), pressure (`u`), distance (`u`), tilt
(`ff`), rotation (`f`), slider (`i`), wheel (`fi`), button (`uuu`), frame (`u`);
zwp_tablet_v2 request destroy and events name (`s`), id (`uu`), path (`s`), done,
removed.  zwp_tablet_pad_v2 is described (requests set_feedback `usu`, destroy;
events group `n`, path `s`, buttons `u`, done, button `uuu`, enter `uoo`, leave `uo`,
removed) only so that pad_added names an interface: the pad group, ring and strip
are not described and the compositor never announces a pad.  The header
`wayland/tablet-unstable-v2-client-protocol.h` follows the upstream client header's
names; its events reach listeners through the generic dispatch.

The fractional scale and viewporter protocols were checked against the pinned
descriptions above. wp_fractional_scale_manager_v1 v1 requests destroy (0) and
get_fractional_scale (1, `no`), no events, error fractional_scale_exists (0);
wp_fractional_scale_v1 v1 request destroy (0) and event preferred_scale (0,
`u`, the scale's numerator over 120). wp_viewporter v1 requests destroy (0)
and get_viewport (1, `no`), no events, error viewport_exists (0); wp_viewport
v1 requests destroy (0), set_source (1, `ffff`) and set_destination (2, `ii`),
no events, errors bad_value (0), bad_size (1), out_of_buffer (2) and no_surface
(3). The function names, signatures and listener layout follow the upstream
client header; enum values are plain macros. The object a get request makes
takes the factory's bound version. preferred_scale reaches its listener through
the generic dispatch. Both headers are private (`userland/desktop/libwayland/`),
not installed; a toolkit built from upstream sources (GTK) generates its own
code from the same XML and does not use them.

The compositor's side of the client's scale (`userland/desktop/wayland/`) was
checked against the same pinned descriptions and the pinned Wayland 1.23.1
description. wl_surface v4 request set_buffer_scale (8, `i`; error
invalid_scale 0 for a scale below one) is double-buffered and divides the
buffer's size into the surface's; damage (2, `iiii`) is in the surface's units
and damage_buffer (9, `iiii`, since 4) in the buffer's pixels. wl_output v4
mode (1, `uiii`) gives the pixels the plane is shown on and scale (3, `i`)
the scale rounded up to a whole number. wp_fractional_scale_manager_v1 v1 is
global 31 and wp_fractional_scale_v1 sends preferred_scale (0, `u`) when its
object is made, before the first configure and when the scale changes; a
second object for a surface is fractional_scale_exists (0). zxdg_output_manager_v1
v3 is global 32: requests destroy (0) and get_xdg_output (1, `no`);
zxdg_output_v1 request destroy (0) and events logical_position (0, `ii`),
logical_size (1, `ii`), done (2, deprecated since 3: version 3 is ended by
wl_output's done), name (3, `s`, since 2) and description (4, `s`, since 2).

## Protocol description license notices

For the source interface descriptions (not imported implementation), the
applicable MIT-style notices are retained here. The independent implementation
and original zedBSD protocol use the Zlib license stated in each source file.

Wayland core protocol:

```
Copyright © 2008-2011 Kristian Høgsberg
Copyright © 2010-2011 Intel Corporation
Copyright © 2012-2013 Collabora, Ltd.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

xdg-shell:

```
Copyright © 2008-2013 Kristian Høgsberg
Copyright © 2013 Rafael Antognolli
Copyright © 2013 Jasper St. Pierre
Copyright © 2010-2013 Intel Corporation
Copyright © 2015-2017 Samsung Electronics Co., Ltd
Copyright © 2015-2017 Red Hat Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

primary-selection-unstable-v1:

```
Copyright © 2015, 2016 Red Hat

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

tablet-unstable-v2:

```
Copyright 2014 © Stephen "Lyude" Chandler Paul
Copyright 2015-2016 © Red Hat, Inc.

Permission is hereby granted, free of charge, to any person
obtaining a copy of this software and associated documentation files
(the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of the Software,
and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice (including the
next paragraph) shall be included in all copies or substantial
portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT.  IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS
BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

xdg-activation-v1:

```
Copyright © 2020 Aleix Pol Gonzalez <aleixpol@kde.org>
Copyright © 2020 Carlos Garnacho <carlosg@gnome.org>

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

content-type-v1:

```
Copyright © 2021 Emmanuel Gil Peyrot
Copyright © 2022 Xaver Hugl

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

fractional-scale-v1:

```
Copyright © 2022 Kenny Levinsen

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

viewporter:

```
Copyright © 2013-2016 Collabora, Ltd.

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

xdg-output-unstable-v1:

```
Copyright © 2017 Red Hat Inc.

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

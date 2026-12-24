DisplaySink for Android
=======================

An Android device (a phone, a tablet or a TV) that a PC on the same network uses as an extended
display.  The app waits for a PC, asks which PC may show its screen, and then shows that screen
until the PC or the user ends it.  The PC's side is the PC mode of mikuterm on Windows or the
Display settings of zedBSD; both speak zedBSD's Network Display protocol
(`docs/specs/displaysink.md`), and so does this app.

The app is one window of libkeiland's Android layer with a small body of C (`jni/`) and two Java
classes (`java/`).  The parts it shares with mikuterm are used from `apps/terminal/common` and
`apps/libkeiland` without being copied.  The build uses no Gradle: one CMake project makes the
native libraries, compiles the Java, links the resources and signs the apk.

What the build needs
--------------------

- CMake 3.20 or later, Ninja, a JDK 17 or later (`javac`, `keytool`) and `zip`.
- The Android SDK with `build-tools;35.0.0`, `platforms;android-35` and `platform-tools`
  (`emulator` and a system image to try the app).
- The Android NDK r28 (28.2.13676358).
- Python 3 with Pillow, only to make the TV's banner again.

Building
--------

    cmake -S apps/displaysink-tv/android -B build/displaysink -G Ninja \
      -DANDROID_SDK_ROOT=$HOME/opt/android-sdk -DANDROID_NDK_ROOT=$HOME/opt/android-ndk-r28c
    cmake --build build/displaysink --target apk

`ANDROID_SDK_ROOT` and `ANDROID_NDK_ROOT` can also come from the environment (the SDK from
`ANDROID_HOME` too).  The apk is `build/displaysink/displaysink-<version>.apk`, with its SHA-256
in `displaysink-<version>.apk.sha256`.  `DISPSINK_ANDROID_ABIS` chooses the ABIs it carries
(default `arm64-v8a;armeabi-v7a;x86;x86_64;riscv64`; for a quick try, `arm64-v8a;x86_64`).

To put it on a device or an emulator, then start it:

    cmake --build build/displaysink --target install-apk run

`DISPSINK_ADB_SERIAL` picks the device when more than one is attached.

Signing and a release
---------------------

By default the apk is signed with a debug key that the build makes in its own folder, so a
build folder's apk cannot update another folder's (uninstall first).  The apk is also
debuggable, and a debuggable build takes an extra of the intent that starts it, `adv_to`, an
address the advertisement is also sent to (a test aid for an emulator, whose network carries no
broadcast).  A release is built with the debug mode off, a key store and the key's alias, and the
store's password in the environment (it is never put on a command line):

    DISPSINK_KS_PASS=... cmake -S apps/displaysink-tv/android -B build/release -G Ninja \
      -DANDROID_SDK_ROOT=... -DANDROID_NDK_ROOT=... \
      -DDISPSINK_KEYSTORE=/path/to/release.jks -DDISPSINK_KEY_ALIAS=<alias> \
      -DDISPSINK_DEBUGGABLE=OFF

Keep the key store out of the source tree.

Using it
--------

1. Put the device and the PC on the same network and start DisplaySink on the device.  It shows
   its name, a verification code and its addresses.
2. On the PC, choose the device in DisplaySink (PC mode) or in zedBSD's Settings > Display.
3. The device asks "Allow this PC?" and shows the PC's address and a verification code.  Check
   that the PC shows the same code, then choose Allow (touch it, or press the remote's centre key
   or Enter).  Back, Esc, Deny or ten seconds without an answer refuse the PC.
4. The PC's screen appears.  On a remote control the arrow keys and the centre key go to the PC
   (the centre key as Enter), touch and a mouse act as the PC's pointer, and Back twice in a row
   ends the session.  On the waiting screen, Back leaves the app.

The app listens only while it is on the screen, and the screen stays on only while a PC's picture
is shown.

Privacy
-------

While the app waits for a PC (the waiting screen and the question) it broadcasts the device's name
and an identifier that stays the same on this device to the local network every two seconds, so
that the PC can list it.  On a network you do not trust, leave the app when you are not using it,
and keep in mind that the device's name can contain a person's name.

What is in the app
------------------

The fonts and their licenses are packed in the apk (`assets/licenses/`): Mahora (under the zlib
License of the whole tree), DroidSansFallback (Apache License 2.0) and the zedBSD license. The bold
outlines of libtruetype follow FreeType, whose license (FreeType Project License) and notice are
packed there too.

The carry-less product in libcrypto's AES-GCM follows BearSSL 0.6, whose MIT License is packed
there too (`BearSSL-LICENSE.txt`).

The arm64 code of the H.264 decoder includes clang's `<arm_neon.h>`, whose permission notice is
packed there too (`arm_neon-LICENSE.txt`).

The TV's banner
---------------

The picture that a TV's launcher shows, `res/drawable-xhdpi/banner.png` (320x180), is made by
this command from the tree's top; run it again to change it:

    python3 -I - <<'PY'
    from PIL import Image, ImageDraw, ImageFont
    W, H = 320, 180
    im = Image.new("RGB", (W, H), "#181C20")
    d = ImageDraw.Draw(im)
    k = 120 / 108.0; ox, oy = 12, 30
    def p(x, y): return (ox + x * k, oy + y * k)
    d.rounded_rectangle([p(30, 34), p(78, 66)], radius=4 * k, outline="#F2F4F8", width=round(6 * k))
    d.line([p(54, 66), p(54, 74)], fill="#F2F4F8", width=round(6 * k))
    d.line([p(44, 74), p(64, 74)], fill="#F2F4F8", width=round(6 * k))
    for r in (8, 14):
        c = p(78, 34); d.arc([c[0] - r * k, c[1] - r * k, c[0] + r * k, c[1] + r * k], -90, 0, fill="#58A6FF", width=round(4 * k))
    f = ImageFont.truetype("userland/desktop/fonts/mahora/Mahora-Bold.ttf", 34)
    d.text((140, H / 2), "DisplaySink", font=f, fill="#ECF2F8", anchor="lm")
    im.save("apps/displaysink-tv/android/res/drawable-xhdpi/banner.png", optimize=True)
    PY

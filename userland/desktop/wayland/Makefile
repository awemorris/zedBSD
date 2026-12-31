# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Wayland compositor: every window composed with Vulkan into a
# VK_KHR_display swapchain.
#

WAYLAND_MAKEFILE_DIR := $(dir $(lastword $(MAKEFILE_LIST)))

include $(WAYLAND_MAKEFILE_DIR)../package.mk
include $(WAYLAND_MAKEFILE_DIR)../libonline/sources.mk
include $(WAYLAND_MAKEFILE_DIR)backend/zedbsd/sources.mk
include $(WAYLAND_MAKEFILE_DIR)backend/security-key/sources.mk

KEILAND_SHOT_SOURCE := userland/desktop/wayland/shot-none.c

ifeq ($(ZEDBSD_TEST_SCREEN_CAPTURE),y)
KEILAND_SHOT_SOURCE := userland/desktop/wayland/shot.c
endif
KEILAND_SOURCES := \
	userland/desktop/wayland/main.c \
	userland/desktop/wayland/wire.c \
	userland/desktop/wayland/memory-short.c \
	userland/desktop/wayland/objects.c \
	userland/desktop/wayland/protocol.c \
	userland/desktop/wayland/display.c \
	$(KL_BACKEND_ZEDBSD_SOURCES) \
	$(LIBONLINE_CORE_SOURCES) \
	userland/desktop/wayland/gpu-host.c \
	userland/desktop/wayland/seat.c \
	userland/desktop/wayland/input.c \
	userland/desktop/wayland/input-thread.c \
	userland/desktop/wayland/seat-answer.c \
	userland/desktop/wayland/cursor-box.c \
	userland/desktop/wayland/tablet.c \
	userland/desktop/wayland/touch.c \
	userland/desktop/wayland/touchpad.c \
	userland/desktop/wayland/pointer-accel.c \
	userland/desktop/wayland/network-info.c \
	userland/desktop/wayland/super-tap.c \
	userland/desktop/wayland/apps.c \
	userland/desktop/wayland/apps-bar.c \
	userland/desktop/wayland/switcher.c \
	userland/desktop/wayland/switcher-shell.c \
	userland/desktop/wayland/layout.c \
	userland/desktop/wayland/swipe.c \
	userland/desktop/wayland/edge.c \
	userland/desktop/wayland/arrange.c \
	userland/desktop/wayland/arrange-shell.c \
	userland/desktop/wayland/half.c \
	userland/desktop/wayland/half-shell.c \
	userland/desktop/wayland/power-layout.c \
	userland/desktop/wayland/lock-clock.c \
	userland/desktop/wayland/dnd-state.c \
	userland/desktop/wayland/lock-swipe.c \
	userland/desktop/wayland/lock-key.c \
	userland/desktop/wayland/secret-log.c \
	userland/desktop/wayland/input-secret.c \
	userland/desktop/wayland/lock-keypad.c \
	userland/desktop/wayland/lock-keypad-draw.c \
	userland/desktop/wayland/power-dialog.c \
	userland/desktop/wayland/title-tap.c \
	userland/desktop/wayland/field-text.c \
	userland/desktop/wayland/lid.c \
	userland/desktop/wayland/sleep-rules.c \
	userland/desktop/wayland/sleep.c \
	userland/desktop/wayland/output-switch.c \
	userland/desktop/wayland/output-fault.c \
	userland/desktop/wayland/heads.c \
	userland/desktop/wayland/plane.c \
	userland/desktop/wayland/surface-outputs.c \
	userland/desktop/wayland/displays.c \
	userland/desktop/wayland/displays-shell.c \
	userland/desktop/wayland/rotate.c \
	userland/desktop/wayland/output-rotate.c \
	userland/desktop/wayland/resolution.c \
	userland/desktop/wayland/output-resolution.c \
	userland/desktop/wayland/scale.c \
	userland/desktop/wayland/output-scale.c \
	userland/desktop/wayland/turn.c \
	userland/desktop/wayland/compose.c \
	userland/desktop/wayland/gpu-lost.c \
	userland/desktop/wayland/scene.c \
	userland/desktop/wayland/import.c \
	userland/desktop/wayland/shm.c \
	userland/desktop/wayland/glass.c \
	userland/desktop/wayland/shell.c \
	userland/desktop/wayland/home.c \
	userland/desktop/wayland/spawn.c \
	userland/desktop/wayland/corner.c \
	userland/desktop/wayland/keyboard.c \
	userland/desktop/wayland/keyboard-layout.c \
	userland/desktop/wayland/keyboard-hand.c \
	userland/desktop/wayland/hand-cloud.c \
	userland/desktop/wayland/menu.c \
	userland/desktop/wayland/menu-shell.c \
	userland/desktop/wayland/titlebar.c \
	userland/desktop/wayland/popup.c \
	userland/desktop/wayland/toplevel.c \
	userland/desktop/wayland/sheet.c \
	userland/desktop/wayland/subsurface.c \
	userland/desktop/wayland/keymap.c \
	userland/desktop/wayland/data.c \
	userland/desktop/wayland/icons.c \
	userland/desktop/wayland/titlebar-shell.c \
	userland/desktop/wayland/decoration.c \
	userland/desktop/wayland/cursor.c \
	userland/desktop/wayland/cursor-plane.c \
	userland/desktop/wayland/cursor-thread.c \
	userland/desktop/wayland/viewport.c \
	userland/desktop/wayland/content-type.c \
	userland/desktop/wayland/game.c \
	userland/desktop/wayland/scanout.c \
	userland/desktop/wayland/scanout-rules.c \
	userland/desktop/wayland/overlay.c \
	userland/desktop/wayland/overlay-state.c \
	userland/desktop/wayland/frame-pace.c \
	userland/desktop/wayland/activation.c \
	userland/desktop/wayland/theme.c \
	userland/desktop/wayland/panels.c \
	userland/desktop/wayland/backdrop.c \
	userland/desktop/wayland/glass-map.c \
	userland/desktop/wayland/layer-cache.c \
	userland/desktop/wayland/compose-bind.c \
	userland/desktop/wayland/compose-text.c \
	userland/desktop/wayland/draw-list.c \
	userland/desktop/wayland/render-thread.c \
	userland/desktop/wayland/display-thread.c \
	userland/desktop/wayland/glyph-worker.c \
	userland/desktop/wayland/threads.c \
	userland/desktop/wayland/lane.c \
	userland/desktop/wayland/io.c \
	userland/desktop/wayland/batch.c \
	userland/desktop/wayland/damage.c \
	userland/desktop/wayland/greeter.c \
	userland/desktop/wayland/handoff.c \
	userland/desktop/wayland/role.c \
	userland/desktop/wayland/backend-host.c \
	userland/desktop/wayland/os.c \
	userland/desktop/wayland/primary.c \
	userland/desktop/wayland/network.c \
	userland/desktop/wayland/volume.c \
	userland/desktop/wayland/media.c \
	userland/desktop/wayland/accounts.c \
	userland/desktop/wayland/online-daemons.c \
	userland/desktop/wayland/online-bar.c \
	userland/desktop/wayland/recording-bar.c \
	userland/desktop/wayland/cloud-bar.c \
	userland/desktop/wayland/media-library.c \
	userland/desktop/wayland/language.c \
	userland/desktop/wayland/settings.c \
	userland/desktop/wayland/settings-store.c \
	$(KEILAND_SHOT_SOURCE) \
	userland/desktop/wayland/screenshot.c \
	userland/desktop/wayland/record-nv12.c \
	userland/desktop/wayland/record-pictures.c \
	userland/desktop/wayland/record-area.c \
	userland/desktop/wayland/record.c \
	userland/desktop/wayland/record-panel.c \
	userland/desktop/wayland/record-window.c \
	userland/desktop/recorder/record-wire.c \
	userland/desktop/wayland/system.c \
	userland/desktop/wayland/sysmon.c \
	userland/desktop/wayland/notify.c \
	userland/desktop/wayland/notify-shell.c \
	userland/desktop/wayland/notify-flow.c \
	userland/desktop/wayland/notify-popup.c \
	userland/desktop/wayland/notify-system.c \
	userland/desktop/wayland/notify-log.c \
	userland/desktop/wayland/mail-shell.c \
	userland/desktop/wayland/phone-shell.c \
	userland/desktop/wayland/printers-shell.c \
	userland/desktop/wayland/bluetooth-shell.c \
	userland/desktop/wayland/audio-stream.c \
	userland/desktop/wayland/bluetooth-ask.c \
	userland/desktop/wayland/admin-ask.c \
	userland/desktop/wayland/confirm-form.c \
	userland/desktop/wayland/pin-words.c \
	userland/desktop/wayland/confirm-ask.c \
	userland/desktop/wayland/confirm-draw.c \
	userland/desktop/wayland/system-dialog.c \
	$(KL_BACKEND_SECURITY_KEY_SOURCES) \
	userland/base/libpasskey/os-zedbsd.c \
	userland/base/libpasskey/transport-nfc.c \
	userland/desktop/website/webauthn-rules.c \
	userland/desktop/website/psl.c \
	userland/desktop/website/psl-table.c \
	userland/desktop/wayland/key-client-data.c \
	userland/desktop/wayland/key-rules.c \
	userland/desktop/wayland/key-states.c \
	userland/desktop/wayland/key-text.c \
	userland/desktop/wayland/key-ask.c \
	userland/desktop/wayland/key-ask-request.c \
	userland/desktop/wayland/key-ask-rules.c \
	userland/desktop/wayland/key-ask-view.c \
	userland/desktop/wayland/key-ask-secret.c \
	userland/desktop/wayland/key-ask-layout.c \
	userland/desktop/wayland/key-ask-picture.c \
	userland/desktop/wayland/key-ask-draw.c \
	userland/desktop/wayland/text-wrap.c \
	userland/desktop/wayland/typed-character.c \
	userland/desktop/wayland/bluetooth-bar.c \
	userland/desktop/wayland/status-panel.c \
	userland/desktop/wayland/power-menu.c \
	userland/desktop/wayland/machine-shell.c \
	userland/desktop/wayland/machine-wait.c \
	userland/desktop/wayland/language-file.c \
	userland/desktop/settings-keys/settings-keys.c \
	userland/desktop/wayland/text-input.c \
	userland/desktop/wayland/client-lend.c \
	userland/desktop/wayland/input-method.c \
	userland/desktop/wayland/desktop.c \
	userland/desktop/wayland/inset.c \
	userland/desktop/wayland/input-mode.c \
	userland/desktop/wayland/edit.c \
	userland/desktop/wayland/clipboard.c \
	userland/desktop/wayland/rdp-headless.c \
	userland/desktop/wayland/rdp-headless-proto.c \
	userland/desktop/wayland/rdp-headless-out.c \
	userland/desktop/wayland/remote-encoder.c \
	userland/desktop/wayland/bridge.c \
	userland/desktop/wayland/bridge-rules.c \
	userland/desktop/wayland/plain-bar-layout.c \
	userland/desktop/wayland/home-grid.c \
	userland/desktop/wayland/plain-bar.c \
	userland/desktop/wayland/plain-shell.c \
	userland/desktop/wayland/host-read-rules.c \
	userland/desktop/wayland/netdisp.c \
	userland/desktop/wayland/netdisp-send.c \
	apps/terminal/common/netdisp-proto.c \
	userland/tests/vkdemo/display.c \
	userland/desktop/artwork/mark.c \
	userland/desktop/picture/color-glyph.c \
	userland/desktop/picture/wallpaper.c

# App Home starts X11 applications through keiland-x11, which starts
# xserver when it is needed; apps.conf is App Home's default list.  Both
# are among the package's data below.

KEILAND_FONT_DATA := \
	/usr/share/fonts/keiland.ttf=userland/desktop/fonts/mahora/Mahora-Regular.ttf \
	/usr/share/fonts/keiland-bold.ttf=userland/desktop/fonts/mahora/Mahora-Bold.ttf \
	/usr/share/fonts/keiland-mono.ttf=userland/desktop/fonts/mahora/Mahora-Mono.ttf \
	/usr/share/fonts/keiland-fallback-mono.ttf=userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf \
	/usr/share/fonts/keiland-fallback.ttf=userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf \
	/usr/share/fonts/keiland-fallback-ja.ttf=userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf \
	/usr/share/fonts/keiland-arabic.ttf=userland/desktop/fonts/noto-sans-arabic/NotoSansArabic-Regular.ttf \
	/usr/share/fonts/keiland-hebrew.ttf=userland/desktop/fonts/noto-sans-hebrew/NotoSansHebrew-Regular.ttf \
	/usr/share/fonts/keiland-thai.ttf=userland/desktop/fonts/noto-sans-thai/NotoSansThai-Regular.ttf \
	/usr/share/fonts/keiland-hangul.ttf=userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf \
	/usr/share/fonts/keiland-symbols2.ttf=userland/desktop/fonts/noto-sans-symbols2/NotoSansSymbols2-Regular.ttf \
	/usr/share/fonts/keiland-symbols.ttf=userland/desktop/fonts/noto-sans-symbols/NotoSansSymbols-Regular.ttf \
	/usr/share/fonts/keiland-math.ttf=userland/desktop/fonts/noto-sans-math/NotoSansMath-Regular.ttf \
	/usr/share/fonts/keiland-latin.ttf=userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf \
	/usr/share/fonts/keiland-yi.ttf=userland/desktop/fonts/noto-sans-yi/NotoSansYi-Regular.ttf \
	/usr/share/fonts/keiland-devanagari.ttf=userland/desktop/fonts/noto-sans-devanagari/NotoSansDevanagari-Regular.ttf \
	/usr/share/fonts/keiland-bengali.ttf=userland/desktop/fonts/noto-sans-bengali/NotoSansBengali-Regular.ttf \
	/usr/share/fonts/keiland-kannada.ttf=userland/desktop/fonts/noto-sans-kannada/NotoSansKannada-Regular.ttf \
	/usr/share/fonts/keiland-canadian.ttf=userland/desktop/fonts/noto-sans-canadian-aboriginal/NotoSansCanadianAboriginal-Regular.ttf \
	/usr/share/fonts/keiland-tibetan.ttf=userland/desktop/fonts/noto-serif-tibetan/NotoSerifTibetan-Regular.ttf \
	/usr/share/fonts/keiland-armenian.ttf=userland/desktop/fonts/noto-sans-armenian/NotoSansArmenian-Regular.ttf \
	/usr/share/fonts/keiland-georgian.ttf=userland/desktop/fonts/noto-sans-georgian/NotoSansGeorgian-Regular.ttf \
	/usr/share/fonts/keiland-ethiopic.ttf=userland/desktop/fonts/noto-sans-ethiopic/NotoSansEthiopic-Regular.ttf \
	/usr/share/fonts/keiland-lao.ttf=userland/desktop/fonts/noto-sans-lao/NotoSansLao-Regular.ttf \
	/usr/share/fonts/keiland-thaana.ttf=userland/desktop/fonts/noto-sans-thaana/NotoSansThaana-Regular.ttf \
	/usr/share/licenses/keiland-fonts/Mahora-LICENSE.txt=userland/desktop/fonts/mahora/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/JetBrainsMono-OFL.txt=userland/desktop/fonts/jetbrains-mono/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/DroidSansFallback-LICENSE.txt=userland/desktop/fonts/droid-sans-fallback/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/VL-Gothic-LICENSE.txt=userland/desktop/fonts/vl-gothic/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansArabic-OFL.txt=userland/desktop/fonts/noto-sans-arabic/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansHebrew-OFL.txt=userland/desktop/fonts/noto-sans-hebrew/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansThai-OFL.txt=userland/desktop/fonts/noto-sans-thai/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/GothicA1-OFL.txt=userland/desktop/fonts/gothic-a1/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansSymbols2-OFL.txt=userland/desktop/fonts/noto-sans-symbols2/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansSymbols-OFL.txt=userland/desktop/fonts/noto-sans-symbols/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansMath-OFL.txt=userland/desktop/fonts/noto-sans-math/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSans-OFL.txt=userland/desktop/fonts/noto-sans/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansYi-OFL.txt=userland/desktop/fonts/noto-sans-yi/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansDevanagari-OFL.txt=userland/desktop/fonts/noto-sans-devanagari/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansBengali-OFL.txt=userland/desktop/fonts/noto-sans-bengali/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansKannada-OFL.txt=userland/desktop/fonts/noto-sans-kannada/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansCanadianAboriginal-OFL.txt=userland/desktop/fonts/noto-sans-canadian-aboriginal/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSerifTibetan-OFL.txt=userland/desktop/fonts/noto-serif-tibetan/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansArmenian-OFL.txt=userland/desktop/fonts/noto-sans-armenian/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansGeorgian-OFL.txt=userland/desktop/fonts/noto-sans-georgian/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansEthiopic-OFL.txt=userland/desktop/fonts/noto-sans-ethiopic/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansLao-OFL.txt=userland/desktop/fonts/noto-sans-lao/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/NotoSansThaana-OFL.txt=userland/desktop/fonts/noto-sans-thaana/LICENSE.txt \
	/usr/share/licenses/keiland-fonts/+LICENSE=userland/base/licenses/keiland-fonts/+LICENSE

KEILAND_DATA := $(KEILAND_FONT_DATA) \
	/usr/libexec/keiland-x11=userland/desktop/wayland/keiland-x11 \
	/etc/keiland/apps.conf=userland/desktop/wayland/apps.conf \
	/usr/share/licenses/keiland/Public-Suffix-List-MPL-2.0=userland/base/licenses/browser/Public-Suffix-List-MPL-2.0 \
	/usr/share/licenses/keiland/+LICENSE=userland/base/licenses/keiland/+LICENSE

$(eval $(call USERLAND_PACKAGE,wayland,wayland - Wayland compositor,x86_64,y,basic,$(KEILAND_SOURCES),y,desktop,desktop/wayland,desktop/libvulkan desktop/libtruetype desktop/libkeiland desktop/sessiond desktop/mediastorage desktop/libmedia desktop/libpng base/libz base/libcrypto desktop/libjpeg desktop/fonts/noto-color-emoji desktop/fonts/hand-hershey,0755,program,$(KEILAND_DATA),,usr/bin))

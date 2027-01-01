# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Read once: the top-level build includes this through vmunix.mk and again
# through userland.mk (which takes KERN_MANPAGES from it).
ifndef ZEDBSD_KERNEL_MK_INCLUDED
ZEDBSD_KERNEL_MK_INCLUDED := 1

KERN_CPPFLAGS := -DKERN_VERSION="$(VERSION)"

#
# Base Kernel Sources
#

KERN_SOURCES := \
	src/kern/main.c \
	src/kern/init.c \
	src/kern/boot.c \
	src/kern/boot-banner.c \
	src/kern/vfs/fd-object.c \
	src/kern/sysctl.c \
	src/kern/proc/resource.c \
	src/kern/panic.c \
	src/kern/entry.c \
	src/kern/lock.c \
	src/kern/waitq.c \
	src/kern/vfs/pipe.c \
	src/kern/dev/cdev.c \
	src/kern/dev/devfs.c \
	src/kern/dev/devfs-attr.c \
	src/kern/kcrt.c \
	src/kern/heap.c \
	src/kern/random.c \
	src/kern/dev/system-event.c \
	src/kern/shutdown.c \
	src/kern/dev/hal-window.c \
	src/kern/dev/pmem.c \
	src/kern/block/cache.c \
	src/kern/dev/dcache.c \
	src/kern/dev/uncached.c \
	src/kern/dev/irq.c \
	src/kern/clock.c \
	src/kern/proc/timer.c \
	src/kern/sched/sched.c \
	src/kern/proc/thread.c \
	src/kern/proc/robust.c \
	src/kern/proc/robust-logic.c \
	src/kern/power/sleep.c \
	src/kern/block/buf.c \
	src/kern/block/readahead.c \
	src/kern/block/writeback.c \
	src/kern/vfs/poll.c \
	src/kern/vfs/file-async.c \
	src/kern/proc/usync.c \
	src/kern/block/disk.c \
	src/kern/dev/device-io.c \
	src/kern/block/io.c \
	src/kern/vfs/inode.c \
	src/kern/proc/process.c \
	src/kern/block/block-identity.c \
	src/kern/block/block-table.c \
	src/kern/vfs/vfs.c \
	src/kern/vfs/disk-summary.c \
	src/kern/vfs/file.c \
	src/kern/vfs/namei.c \
	src/kern/vfs/path-buffer.c \
	src/kern/vfs/namecache.c \
	src/kern/vfs/mount.c \
	src/kern/vfs/shutdown-limit.c \
	src/kern/block/backing-claim.c \
	src/kern/vfs/filedesc.c \
	src/kern/vfs/acl.c \
	src/kern/vfs/quota.c \
	src/kern/tty/tty.c \
	src/kern/tty/tty-csi.c \
	src/kern/tty/tty-input.c \
	src/kern/tty/tty-output.c \
	src/kern/tty/tty-column.c \
	src/kern/tty/tty-line.c \
	src/kern/tty/tty-port-logic.c \
	src/kern/tty/text-display.c \
	src/kern/block/partition.c \
	src/kern/klog.c \
	src/kern/proc/ptrace.c \
	src/kern/power/freeze.c \
	src/kern/vfs/handle.c \
	src/kern/vfs/record-lock.c \
	src/kern/ipc/ipc-logic.c \
	src/kern/ipc/sysv-ipc.c \
	src/kern/ipc/sysv-msg.c \
	src/kern/ipc/sysv-msg-logic.c \
	src/kern/ipc/sysv-shm.c \
	src/kern/ipc/sysv-shm-logic.c \
	src/kern/ipc/posix-mq.c \
	src/kern/ipc/posix-mq-logic.c \
	src/kern/proc/cred.c \
	src/kern/proc/signal.c \
	src/kern/vfs/cwdinfo.c \
	src/kern/exec/elf.c \
	src/kern/exec/exec.c \
	src/kern/exec/exec-args.c \
	src/kern/exec/exec-stack.c \
	src/kern/proc/sandbox.c \
	src/kern/fault.c \
	src/kern/fpe-code.c \
	src/kern/test/user-probe.c \
	src/kern/syscall.c \
	src/kern/uaccess.c \
	src/kern/sha256.c \
	src/kern/tmpfs/tmpfs.c \
	src/kern/tmpfs/tmpfs-dir.c \
	src/kern/tmpfs/tmpfs-pages.c \
	src/kern/tmpfs/tmpfs-slab.c \
	src/kern/test/test-checkpoint.c \
	src/kern/vm/swap.c \
	src/kern/vm/swap-control.c \
	src/kern/vm/swap-header.c \
	src/kern/vm/swap-source.c \
	src/kern/vm/vmspace.c \
	src/kern/vm/vmspace-metadata.c \
	src/kern/vm/vmspace-fault.c \
	src/kern/vm/vmspace-copy.c \
	src/kern/vm/vmspace-fork.c \
	src/kern/vm/vmspace-map.c \
	src/kern/vm/vmspace-lock.c \
	src/kern/vm/vm-lock-table.c \
	src/kern/vm/vm-lock-tree.c \
	src/kern/vm/vmspace-region.c \
	src/kern/vm/vm-data-limit.c \
	src/kern/vm/vmspace-unmap.c \
	src/kern/vm/device.c \
	src/kern/vm/object.c \
	src/kern/vm/object-content.c \
	src/kern/vm/object-fault.c \
	src/kern/vm/object-sync.c \
	src/kern/vm/object-cache.c \
	src/kern/vm/object-prefetch.c \
	src/kern/vm/object-io.c \
	src/kern/vm/object-page.c \
	src/kern/vm/commit.c \
	src/kern/vm/vm-commit-logic.c \
	src/kern/vm/phys.c \
	src/kern/vm/metadata-lock.c \
	src/kern/vm/private-page.c \
	src/kern/vm/page-track.c \
	src/kern/vm/reclaim.c \
	src/kern/vm/pageout.c \
	src/kern/platform/driver-startup.c \
	src/kern/tty/console-device.c \
	src/kern/dev/memory-device.c \
	src/kern/dev/system-device.c \
	src/kern/dev/system-process-file.c \
	src/kern/dev/system-process-file-logic.c \
	src/drivers/generic/dma.c

KERN_MANPAGES := null zero full random console tty pty system fd disk devfs tmpfs

#
# Optional Frameworks & Drivers
#

# [PCI Core]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI=1
KERN_SOURCES += \
	src/drivers/pci/pci.c \
	src/drivers/pci/pci-power.c
KERN_MANPAGES += pci
endif

# [NVMe driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_NVME)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_NVME=1
KERN_SOURCES += \
	src/drivers/pci/pci-nvme.c
KERN_MANPAGES += nvme
endif

# [SATA AHCI driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_AHCI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_AHCI=1
KERN_SOURCES += \
	src/drivers/pci/pci-ahci.c
KERN_MANPAGES += ahci
endif

# [Intel VMD driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_VMD)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_VMD=1
KERN_SOURCES += \
	src/drivers/pci/pci-vmd.c \
	src/drivers/pci/pci-vmd-plan.c
KERN_MANPAGES += vmd
endif

# [Loopback Disk driver]
ifneq ($(filter y,$(CONFIG_DRIVER_LOOP)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_LOOP=1
KERN_SOURCES += \
	src/kern/block/loop.c
KERN_MANPAGES += loop
endif

# [RAM Disk driver]
ifneq ($(filter y,$(CONFIG_DRIVER_RAMDISK)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RAMDISK=1
KERN_SOURCES += \
	src/drivers/generic/ramdisk.c
KERN_MANPAGES += ramdisk
endif

# [UFS]
ifneq ($(filter y,$(CONFIG_DRIVER_FS_UFS)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_FS_UFS=1
KERN_SOURCES += \
	src/kern/fs/ufs.c
KERN_MANPAGES += ufs
endif

# [FAT]
ifneq ($(filter y,$(CONFIG_DRIVER_FS_FAT)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_FS_FAT=1
KERN_SOURCES += \
	src/kern/fs/fat.c
KERN_MANPAGES += fat
endif

# [OverlayFS]
ifneq ($(filter y,$(CONFIG_DRIVER_FS_OVERLAYFS)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_FS_OVERLAYFS=1
KERN_SOURCES += \
	src/kern/fs/overlayfs.c
KERN_MANPAGES += overlayfs
endif

# [Userfs]
ifneq ($(filter y,$(CONFIG_DRIVER_FS_USERFS)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_FS_USERFS=1
KERN_SOURCES += \
	src/kern/fs/userfs-check.c \
	src/kern/fs/userfs-present.c \
	src/kern/fs/userfs-queue.c \
	src/kern/fs/userfs-channel.c \
	src/kern/fs/userfs-mount.c \
	src/kern/fs/userfs-node.c \
	src/kern/fs/userfs-file.c
KERN_MANPAGES += userfs
endif

# [Network Stack]
ifneq ($(filter y,$(CONFIG_KERN_NET)),)
KERN_CPPFLAGS += -DCONFIG_KERN_NET=1
KERN_SOURCES += \
	src/kern/net/core.c \
	src/kern/net/socket.c \
	src/kern/net/socket-file.c \
	src/kern/net/packet-buf.c \
	src/kern/net/packet-socket.c \
	src/kern/net/unix-socket.c \
	src/kern/net/net-device.c \
	src/kern/net/checksum.c \
	src/kern/net/route-socket.c \
	src/kern/net/reassembly.c
KERN_MANPAGES += net
endif

# [IPv4 Stack]
ifneq ($(filter y,$(CONFIG_KERN_NET_IPV4)),)
KERN_CPPFLAGS += -DCONFIG_KERN_NET_IPV4=1
KERN_SOURCES += \
	src/kern/net/ipv4.c \
	src/kern/net/ipv4-frag.c \
	src/kern/net/icmp.c \
	src/kern/net/inet-socket.c \
	src/kern/net/route.c \
	src/kern/net/udp.c \
	src/kern/net/tcp.c \
	src/kern/net/tcp-cubic.c \
	src/kern/net/tcp-bbr.c \
	src/kern/net/tcp-cookie.c
KERN_MANPAGES += ipv4
endif

# [IPv6 Stack]
ifneq ($(filter y,$(CONFIG_KERN_NET_IPV6)),)
KERN_CPPFLAGS += -DCONFIG_KERN_NET_IPV6=1
KERN_SOURCES += \
	src/kern/net/ipv6.c \
	src/kern/net/in6.c \
	src/kern/net/in6-address.c \
	src/kern/net/in6-route.c \
	src/kern/net/in6-neighbor.c \
	src/kern/net/ipv6-frag.c \
	src/kern/net/ipv6-ioctl.c \
	src/kern/net/icmp6.c \
	src/kern/net/nd6.c \
	src/kern/net/mld6.c
KERN_MANPAGES += ipv6
endif

# [Ethernet Stack]
ifneq ($(filter y,$(CONFIG_KERN_NET_ETHERNET)),)
KERN_CPPFLAGS += -DCONFIG_KERN_NET_ETHERNET=1
KERN_SOURCES += \
	src/kern/net/arp.c \
	src/kern/net/ethernet.c
KERN_MANPAGES += ethernet
endif

# [WiFi Stack]
ifneq ($(filter y,$(CONFIG_KERN_NET_WIFI)),)
KERN_CPPFLAGS += -DCONFIG_KERN_NET_WIFI=1
KERN_SOURCES += \
	src/kern/net/wifi/wlan-crypto.c \
	src/kern/net/wifi/wlan-frame.c \
	src/kern/net/wifi/wlan-wpa2-codec.c \
	src/kern/net/wifi/wlan-wpa2.c \
	src/kern/net/wifi/wlan-fullmac.c \
	src/kern/net/wifi/wlan-l2.c \
	src/kern/net/wifi/wlan-ba.c \
	src/kern/net/wifi/wlan-ht.c \
	src/kern/net/wifi/wlan-reorder.c \
	src/kern/net/wifi/wlan.c
KERN_MANPAGES += wifi
endif

# [USB CDC driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_CDC) $(CONFIG_DRIVER_USB_CDC_NCM) $(CONFIG_DRIVER_USB_CDC_ECM)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_CDC=1
KERN_SOURCES += \
	src/drivers/usb/usb-cdc-notification.c
endif

# [USB CDC NCM Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_CDC_NCM)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_CDC_NCM=1
KERN_SOURCES += \
	src/drivers/usb/usb-cdc-ncm.c \
	src/drivers/usb/usb-cdc-ncm-net.c
KERN_MANPAGES += usb-ncm
endif

# [USB CDC ECM Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_CDC_ECM)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_CDC_ECM=1
KERN_SOURCES += \
	src/drivers/usb/usb-cdc-ecm.c
KERN_MANPAGES += usb-ecm
endif

# [Realtek RTL8125 PCIe Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_RTL8125)),)
KERN_CPPFLAGS += \
	-DCONFIG_DRIVER_PCI_RTL8125=1
KERN_SOURCES += \
	src/drivers/ethernet/rtl8125.c
KERN_MANPAGES += rtl8125
endif

# [Realtek RTL8111/8168 PCIe Gigabit Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_RTL8168)),)
KERN_CPPFLAGS += \
	-DCONFIG_DRIVER_PCI_RTL8168=1
KERN_SOURCES += \
	src/drivers/ethernet/rtl8168.c
KERN_MANPAGES += rtl8168
endif

# [Intel e1000 family (82574, I219) PCIe Gigabit Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_INTEL_GBE)),)
KERN_CPPFLAGS += \
	-DCONFIG_DRIVER_PCI_INTEL_GBE=1
KERN_SOURCES += \
	src/drivers/ethernet/intel-gbe.c
KERN_MANPAGES += intel-gbe
endif

# [Realtek RTL8156/8157 USB Ethernet vendor mode driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_RTL815X)),)
KERN_CPPFLAGS += \
	-DCONFIG_DRIVER_USB_RTL815X=1
KERN_SOURCES += \
	src/drivers/usb/usb-rtl815x.c \
	src/drivers/usb/usb-rtl815x-frame.c
KERN_MANPAGES += rtl815x
endif

# [RPi4 Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_RPI4_ETHERNET)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI4_ETHERNET=1
KERN_SOURCES += \
	src/drivers/platform/rpi4/rpi4-ethernet.c \
	src/drivers/ethernet/bcm54213pe.c
KERN_MANPAGES += rpi4-ethernet
endif

# [RPi5 Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_RPI5_ETHERNET)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI5_ETHERNET=1
KERN_SOURCES += \
	src/drivers/ethernet/cadence-gem.c \
	src/drivers/ethernet/mii-phy.c \
	src/drivers/ethernet/bcm54213pe.c \
	src/drivers/platform/rpi5/rp1-ethernet.c
KERN_MANPAGES += rpi5-ethernet
endif

# [Vision Five 2 Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_VF2_ETHERNET)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_VF2_ETHERNET=1
KERN_SOURCES += \
	src/drivers/platform/visionfive2/vf2-ethernet.c \
	src/drivers/ethernet/dw-eqos.c \
	src/drivers/ethernet/mii-phy.c \
	src/drivers/ethernet/yt8531.c
KERN_MANPAGES += vf2-ethernet
endif

# [Moonphaser SoC v1 SD card slot driver]
ifneq ($(filter y,$(CONFIG_DRIVER_MP1_SDIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_MP1_SDIO=1
KERN_SOURCES += \
	src/drivers/platform/mp1/mp1-mmc.c \
	src/drivers/mmc/sd-card.c \
	src/drivers/mmc/mmc-slot.c
KERN_MANPAGES += mp1-mmc
endif

# [Moonphaser SoC v1 Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_MP1_ETHERNET)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_MP1_ETHERNET=1
KERN_SOURCES += src/drivers/platform/mp1/mp1-ethernet.c
KERN_MANPAGES += mp1-ethernet
endif

# [Moonphaser SoC v1 PCI Express root port driver]
ifneq ($(filter y,$(CONFIG_DRIVER_MP1_PCIE)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_MP1_PCIE=1
KERN_SOURCES += src/drivers/platform/mp1/mp1-pcie.c
KERN_MANPAGES += mp1-pcie
endif

# [PC/AT NE2000-compatible ISA Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_NE2000)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_NE2000=1
KERN_SOURCES += \
	src/drivers/isa/ne2000.c
KERN_MANPAGES += ne2000
endif

# [PC-98 LGY98 C-BUS Ethernet driver]
ifneq ($(filter y,$(CONFIG_DRIVER_LGY98)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_LGY98=1
KERN_SOURCES += \
	src/drivers/platform/pc98/pc98-lgy98.c
KERN_MANPAGES += lgy98
endif

# [Intel Wi-Fi PCIe driver]
INTEL_WIFI_SELECTED := $(if $(strip $(CONFIG_DRIVER_PCI_INTEL_AX211)),$(CONFIG_DRIVER_PCI_INTEL_AX211),$(CONFIG_DRIVER_PCI_INTEL_WIFI))
ifneq ($(filter y,$(INTEL_WIFI_SELECTED)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_INTEL_WIFI=1
KERN_SOURCES += \
	src/drivers/wifi/intel-wifi/intel-wifi.c \
	src/drivers/wifi/intel-wifi/intel-wifi-assoc.c \
	src/drivers/wifi/intel-wifi/intel-wifi-assoc-legacy.c \
	src/drivers/wifi/intel-wifi/intel-wifi-blockack.c \
	src/drivers/wifi/intel-wifi/intel-wifi-boot.c \
	src/drivers/wifi/intel-wifi/intel-wifi-boot-split.c \
	src/drivers/wifi/intel-wifi/intel-wifi-bss.c \
	src/drivers/wifi/intel-wifi/intel-wifi-caps.c \
	src/drivers/wifi/intel-wifi/intel-wifi-cmdq.c \
	src/drivers/wifi/intel-wifi/intel-wifi-command.c \
	src/drivers/wifi/intel-wifi/intel-wifi-devices.c \
	src/drivers/wifi/intel-wifi/intel-wifi-dma.c \
	src/drivers/wifi/intel-wifi/intel-wifi-firmware.c \
	src/drivers/wifi/intel-wifi/intel-wifi-fwapi.c \
	src/drivers/wifi/intel-wifi/intel-wifi-gen1-ba.c \
	src/drivers/wifi/intel-wifi/intel-wifi-gen1-desc.c \
	src/drivers/wifi/intel-wifi/intel-wifi-gen1-dma.c \
	src/drivers/wifi/intel-wifi/intel-wifi-init.c \
	src/drivers/wifi/intel-wifi/intel-wifi-key.c \
	src/drivers/wifi/intel-wifi/intel-wifi-mmio.c \
	src/drivers/wifi/intel-wifi/intel-wifi-nvm.c \
	src/drivers/wifi/intel-wifi/intel-wifi-paging.c \
	src/drivers/wifi/intel-wifi/intel-wifi-pci-mmio.c \
	src/drivers/wifi/intel-wifi/intel-wifi-pci.c \
	src/drivers/wifi/intel-wifi/intel-wifi-phydb.c \
	src/drivers/wifi/intel-wifi/intel-wifi-protocol.c \
	src/drivers/wifi/intel-wifi/intel-wifi-ratectl.c \
	src/drivers/wifi/intel-wifi/intel-wifi-ratefw.c \
	src/drivers/wifi/intel-wifi/intel-wifi-ratetable.c \
	src/drivers/wifi/intel-wifi/intel-wifi-runtime-start.c \
	src/drivers/wifi/intel-wifi/intel-wifi-runtime.c \
	src/drivers/wifi/intel-wifi/intel-wifi-rx.c \
	src/drivers/wifi/intel-wifi/intel-wifi-scan-session.c \
	src/drivers/wifi/intel-wifi/intel-wifi-scan.c \
	src/drivers/wifi/intel-wifi/intel-wifi-trans.c \
	src/drivers/wifi/intel-wifi/intel-wifi-trans-gen1.c \
	src/drivers/wifi/intel-wifi/intel-wifi-trans-gen1-rx.c \
	src/drivers/wifi/intel-wifi/intel-wifi-trans-gen1-tx.c \
	src/drivers/wifi/intel-wifi/intel-wifi-trans-gen2.c \
	src/drivers/wifi/intel-wifi/intel-wifi-transport-backend.c \
	src/drivers/wifi/intel-wifi/intel-wifi-tx-ring.c \
	src/drivers/wifi/intel-wifi/intel-wifi-tx.c
KERN_MANPAGES += intel-wifi
KERN_REQ_FIRMWARE += intel-wifi-firmware
endif

# [MediaTek MT792x PCIe Wi-Fi driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_MT792X)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_MT792X=1
KERN_SOURCES += \
	src/drivers/wifi/mt792x/mt792x-caps.c \
	src/drivers/wifi/mt792x/mt792x-cmdbss.c \
	src/drivers/wifi/mt792x/mt792x-cmdfw.c \
	src/drivers/wifi/mt792x/mt792x-cmdscan.c \
	src/drivers/wifi/mt792x/mt792x-devices.c \
	src/drivers/wifi/mt792x/mt792x-dma.c \
	src/drivers/wifi/mt792x/mt792x-frame.c \
	src/drivers/wifi/mt792x/mt792x-fwfile.c \
	src/drivers/wifi/mt792x/mt792x-fwimage.c \
	src/drivers/wifi/mt792x/mt792x-fwload.c \
	src/drivers/wifi/mt792x/mt792x-mcu.c \
	src/drivers/wifi/mt792x/mt792x-mcuq.c \
	src/drivers/wifi/mt792x/mt792x-mmio.c \
	src/drivers/wifi/mt792x/mt792x-pci.c \
	src/drivers/wifi/mt792x/mt792x-publish.c \
	src/drivers/wifi/mt792x/mt792x-radio.c \
	src/drivers/wifi/mt792x/mt792x-recover.c \
	src/drivers/wifi/mt792x/mt792x-regd.c \
	src/drivers/wifi/mt792x/mt792x-remap.c \
	src/drivers/wifi/mt792x/mt792x-report.c \
	src/drivers/wifi/mt792x/mt792x-ring.c \
	src/drivers/wifi/mt792x/mt792x-rxd.c \
	src/drivers/wifi/mt792x/mt792x-token.c \
	src/drivers/wifi/mt792x/mt792x-txd.c \
	src/drivers/wifi/mt792x/mt792x-txrx.c
KERN_MANPAGES += mt792x
KERN_REQ_FIRMWARE += mt792x-firmware
endif

# [Realtek RTL8822BU USB WiFi driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_RTL8822BU)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_RTL8822BU=1
KERN_SOURCES += \
	src/drivers/usb/usb-rtl8822bu.c \
	src/drivers/wifi/rtl8822b/rtl8822b.c \
	src/drivers/wifi/rtl8822b/rtl8822b-security.c
KERN_MANPAGES += rtl8822bu
KERN_REQ_FIRMWARE += rtl8822b-firmware
endif

# [RPi4 WiFi driver]
ifneq ($(filter y,$(CONFIG_DRIVER_RPI4_WIFI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI4_WIFI=1
KERN_SOURCES += \
	src/drivers/platform/rpi4/rpi4-wifi.c \
	src/drivers/platform/rpi-common/rpi-mmc-irq.c \
	src/drivers/platform/rpi-common/rpi-sdio-host.c \
	src/drivers/platform/rpi-common/rpi-sdio.c \
	src/drivers/wifi/bcm43455/bcm43455.c \
	src/drivers/wifi/bcm43455/bcm43455-bcdc.c \
	src/drivers/wifi/bcm43455/bcm43455-bus.c \
	src/drivers/wifi/bcm43455/bcm43455-chip.c \
	src/drivers/wifi/bcm43455/bcm43455-event.c \
	src/drivers/wifi/bcm43455/bcm43455-files.c \
	src/drivers/wifi/bcm43455/bcm43455-nvram.c \
	src/drivers/wifi/bcm43455/bcm43455-radio.c \
	src/drivers/wifi/bcm43455/bcm43455-sdpcm.c \
	src/drivers/wifi/bcm43455/bcm43455-station.c
KERN_MANPAGES += rpi4-wifi
KERN_REQ_FIRMWARE += bcm43455-firmware
endif

# [RPi5 WiFi driver]
ifneq ($(filter y,$(CONFIG_DRIVER_RPI5_WIFI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI5_WIFI=1
KERN_SOURCES += \
	src/drivers/platform/rpi5/rpi5-wifi.c \
	src/drivers/wifi/bcm43455/bcm43455.c \
	src/drivers/wifi/bcm43455/bcm43455-bcdc.c \
	src/drivers/wifi/bcm43455/bcm43455-bus.c \
	src/drivers/wifi/bcm43455/bcm43455-chip.c \
	src/drivers/wifi/bcm43455/bcm43455-event.c \
	src/drivers/wifi/bcm43455/bcm43455-files.c \
	src/drivers/wifi/bcm43455/bcm43455-nvram.c \
	src/drivers/wifi/bcm43455/bcm43455-radio.c \
	src/drivers/wifi/bcm43455/bcm43455-sdpcm.c \
	src/drivers/wifi/bcm43455/bcm43455-station.c
KERN_MANPAGES += rpi5-wifi
KERN_REQ_FIRMWARE += bcm43455-firmware
endif

# [GPU Core]
#  - TODO: Move vk-codec.c to src/drivers/gpu/compiler/
ifneq ($(filter y,$(CONFIG_DRIVER_GPU)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_GPU=1
KERN_SOURCES += \
	src/drivers/gpu/gpu.c \
	src/drivers/gpu/gpu-console.c \
	src/drivers/gpu/gpu-fence.c \
	src/drivers/gpu/display/edid.c \
	src/drivers/gpu/display/link.c \
	src/drivers/gpu/display/modes.c \
	src/drivers/gpu/display/timing.c \
	src/drivers/gpu/compiler/spirv.c \
	src/drivers/gpu/compiler/optimize.c \
	src/drivers/gpu/compiler/skip.c \
	src/drivers/gpu/i915/vk/vk-codec.c \
	src/drivers/gpu/video/vp9-picture.c \
	src/drivers/gpu/video/vp9-tables.c \
	src/drivers/gpu/video/vp9-hcp.c \
	src/drivers/gpu/video/vp9-entropy.c \
	src/drivers/generic/backlight.c
KERN_CPPFLAGS += \
	-DCONFIG_GPU_JOB_RESERVATION_MS=$(CONFIG_GPU_JOB_RESERVATION_MS) \
	-DCONFIG_GPU_JOB_EXECUTION_MS=$(CONFIG_GPU_JOB_EXECUTION_MS) \
	-DCONFIG_GPU_JOB_STOP_MS=$(CONFIG_GPU_JOB_STOP_MS) \
	-DCONFIG_GPU_CONTROL_MS=$(CONFIG_GPU_CONTROL_MS)
KERN_MANPAGES += gpu
endif

# [GPU Native Compute]
# The drivers that take native kernels add their own source for it below.
ifneq ($(filter y,$(CONFIG_GPU_NATIVE_COMPUTE)),)
KERN_CPPFLAGS += -DCONFIG_GPU_NATIVE_COMPUTE=1
endif

# [Legacy 2D Graphics Core]
# Every platform has a backend for it (PC/AT, PC-98, the boot framebuffer),
# so the core also registers /dev/graphics.
ifneq ($(filter y,$(CONFIG_DRIVER_GRAPHICS)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_GRAPHICS=1 -DCONFIG_DRIVER_GRAPHICS_DEVICE=1
KERN_SOURCES += \
	src/drivers/platform/pcat/graphics/vgafont.c
KERN_MANPAGES += graphics
endif

# [Intel i915 GPU Driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_I915)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_I915=1
KERN_SOURCES += \
	src/drivers/gpu/i915/i915.c \
	src/drivers/gpu/i915/command.c \
	src/drivers/gpu/i915/compiler/compile.c \
	src/drivers/gpu/i915/compiler/eu.c \
	src/drivers/gpu/i915/context.c \
	src/drivers/gpu/i915/defaults.c \
	src/drivers/gpu/i915/device.c \
	src/drivers/gpu/i915/device-info.c \
	src/drivers/gpu/i915/display/backlight.c \
	src/drivers/gpu/i915/display/bootfb.c \
	src/drivers/gpu/i915/display/clock.c \
	src/drivers/gpu/i915/display/control.c \
	src/drivers/gpu/i915/display/run-log.c \
	src/drivers/gpu/i915/display/display.c \
	src/drivers/gpu/i915/display/display-power.c \
	src/drivers/gpu/i915/display/dmc-shell.c \
	src/drivers/gpu/i915/display/xd-clock.c \
	src/drivers/gpu/i915/display/xd-ddi.c \
	src/drivers/gpu/i915/display/xd-dmc.c \
	src/drivers/gpu/i915/display/edp-device.c \
	src/drivers/gpu/i915/display/xd9-backlight.c \
	src/drivers/gpu/i915/display/xd9-firmware.c \
	src/drivers/gpu/i915/display/xd9-flip.c \
	src/drivers/gpu/i915/display/xd9-node.c \
	src/drivers/gpu/i915/display/xd9-outputs.c \
	src/drivers/gpu/i915/display/xd9-sagv.c \
	src/drivers/gpu/i915/display/xd9-step.c \
	src/drivers/gpu/i915/display/hpd.c \
	src/drivers/gpu/i915/display/interrupts.c \
	src/drivers/gpu/i915/display/output.c \
	src/drivers/gpu/i915/display/output-modes.c \
	src/drivers/gpu/i915/display/present.c \
	src/drivers/gpu/i915/display/overlay.c \
	src/drivers/gpu/i915/display/vga.c \
	src/drivers/gpu/i915/display/resident.c \
	src/drivers/gpu/i915/display/scanout.c \
	src/drivers/gpu/i915/display/vbt-shell.c \
	src/drivers/gpu/i915/dma.c \
	src/drivers/gpu/i915/engine.c \
	src/drivers/gpu/i915/firmware.c \
	src/drivers/gpu/i915/ggtt.c \
	src/drivers/gpu/i915/gt-power.c \
	src/drivers/gpu/i915/irq.c \
	src/drivers/gpu/i915/job.c \
	src/drivers/gpu/i915/memory.c \
	src/drivers/gpu/i915/migrate.c \
	src/drivers/gpu/i915/mmio.c \
	src/drivers/gpu/i915/park.c \
	src/drivers/gpu/i915/pci.c \
	src/drivers/gpu/i915/perf.c \
	src/drivers/gpu/i915/power.c \
	src/drivers/gpu/i915/ppgtt.c \
	src/drivers/gpu/i915/product.c \
	src/drivers/gpu/i915/pxp.c \
	src/drivers/gpu/i915/request.c \
	src/drivers/gpu/i915/request-queue.c \
	src/drivers/gpu/i915/reset.c \
	src/drivers/gpu/i915/resource.c \
	src/drivers/gpu/i915/runtime-pm.c \
	src/drivers/gpu/i915/session.c \
	src/drivers/gpu/i915/submit.c \
	src/drivers/gpu/i915/sync.c \
	src/drivers/gpu/i915/tlb.c \
	src/drivers/gpu/i915/trace.c \
	src/drivers/gpu/i915/verify-workarounds.c \
	src/drivers/gpu/i915/workarounds.c \
	src/drivers/gpu/i915/worker.c \
	src/drivers/gpu/i915/workqueue.c \
	src/drivers/gpu/i915/mmio-record.c \
	src/drivers/gpu/i915/display/tc-port.c \
	src/drivers/gpu/i915/display/dp-ext-kern.c \
	src/drivers/gpu/i915/display/head.c \
	src/drivers/gpu/i915/display/xd-io.c \
	src/drivers/gpu/i915/display/xd-platform.c \
	src/drivers/gpu/i915/display/xd-display.c \
	src/drivers/gpu/i915/display/xd-diag.c \
	src/drivers/gpu/i915/display/xd-bandwidth.c \
	src/drivers/gpu/i915/display/survey.c \
	src/drivers/gpu/i915/display/xd-vbt.c \
	src/drivers/gpu/i915/display/xd-edid.c \
	src/drivers/gpu/i915/display/xd-aux.c \
	src/drivers/gpu/i915/display/xd-gmbus.c \
	src/drivers/gpu/i915/display/xd-panel.c \
	src/drivers/gpu/i915/display/xd-power.c \
	src/drivers/gpu/i915/display/xd-tc.c \
	src/drivers/gpu/i915/display/xd-tc-port.c \
	src/drivers/gpu/i915/display/xd-dp.c \
	src/drivers/gpu/i915/display/xd-pipe.c \
	src/drivers/gpu/i915/display/xd-dbuf.c \
	src/drivers/gpu/i915/display/xd-planes.c \
	src/drivers/gpu/i915/display/xd-core.c \
	src/drivers/gpu/i915/display/xd-takeover.c \
	src/drivers/gpu/i915/display/xd-screen.c \
	src/drivers/gpu/i915/display/xd-output.c \
	src/drivers/gpu/i915/display/xd-edp.c \
	src/drivers/gpu/i915/display/xd-picture.c \
	src/drivers/gpu/i915/display/xd-hpd.c \
	src/drivers/gpu/i915/vk/vk-batch.c \
	src/drivers/gpu/i915/vk/vk-blit.c \
	src/drivers/gpu/i915/vk/vk-command.c \
	src/drivers/gpu/i915/vk/vk-compute.c \
	src/drivers/gpu/i915/vk/vk-descriptor.c \
	src/drivers/gpu/i915/vk/vk-dispatch.c \
	src/drivers/gpu/i915/vk/vk-draw.c \
	src/drivers/gpu/i915/vk/vk-fence.c \
	src/drivers/gpu/i915/vk/vk-forget.c \
	src/drivers/gpu/i915/vk/vk-image.c \
	src/drivers/gpu/i915/vk/vk-instance.c \
	src/drivers/gpu/i915/vk/vk-math.c \
	src/drivers/gpu/i915/vk/vk-memory.c \
	src/drivers/gpu/i915/vk/vk-object.c \
	src/drivers/gpu/i915/vk/vk-objects.c \
	src/drivers/gpu/i915/vk/vk-pipeline.c \
	src/drivers/gpu/i915/vk/vk-pipeline-prepare.c \
	src/drivers/gpu/i915/vk/vk-render-pass.c \
	src/drivers/gpu/i915/vk/vk-reply.c \
	src/drivers/gpu/i915/vk/vk-state.c \
	src/drivers/gpu/i915/vk/vk-sync.c \
	src/drivers/gpu/i915/vk/vk-transport.c \
	src/drivers/gpu/i915/vk/vk-video.c \
	src/drivers/gpu/i915/vk/vk-video-h264-tables.c \
	src/drivers/gpu/i915/vk/vk-video-mfx.c \
	src/drivers/gpu/i915/vk/vk-video-vdenc.c \
	src/drivers/gpu/i915/vk/vk-video-h265.c \
	src/drivers/gpu/i915/vk/vk-video-hcp.c \
	src/drivers/gpu/i915/vk/vk.c
ifneq ($(filter y,$(CONFIG_GPU_NATIVE_COMPUTE)),)
KERN_SOURCES += src/drivers/gpu/i915/vk/vk-native.c
endif
KERN_MANPAGES += i915
KERN_REQ_FIRMWARE += i915-firmware
endif

# [Intel xe GPU Driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_XE)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_XE=1
KERN_SOURCES += \
	src/drivers/gpu/xe/xe.c \
	src/drivers/gpu/xe/device.c \
	src/drivers/gpu/xe/gt.c \
	src/drivers/gpu/xe/irq.c \
	src/drivers/gpu/xe/mmio.c \
	src/drivers/gpu/xe/platform.c \
	src/drivers/gpu/xe/range.c \
	src/drivers/gpu/xe/pte.c \
	src/drivers/gpu/xe/pat.c \
	src/drivers/gpu/xe/stolen.c \
	src/drivers/gpu/xe/ggtt.c \
	src/drivers/gpu/xe/object.c \
	src/drivers/gpu/xe/ppgtt.c \
	src/drivers/gpu/xe/firmware.c \
	src/drivers/gpu/xe/guc-abi.c \
	src/drivers/gpu/xe/guc.c \
	src/drivers/gpu/xe/huc.c \
	src/drivers/gpu/xe/ct.c \
	src/drivers/gpu/xe/lrc.c \
	src/drivers/gpu/xe/context-state.c \
	src/drivers/gpu/xe/engine.c \
	src/drivers/gpu/xe/context.c \
	src/drivers/gpu/xe/tlb.c \
	src/drivers/gpu/xe/recovery.c \
	src/drivers/gpu/xe/power.c \
	src/drivers/gpu/xe/node.c \
	src/drivers/gpu/xe/session.c \
	src/drivers/gpu/xe/resource.c \
	src/drivers/gpu/xe/command.c \
	src/drivers/gpu/xe/job.c \
	src/drivers/gpu/xe/pm.c \
	src/drivers/gpu/xe/rpm.c \
	src/drivers/gpu/xe/display/bootfb.c \
	src/drivers/gpu/xe/display/dmc.c \
	src/drivers/gpu/xe/display/power-well.c \
	src/drivers/gpu/xe/display/native.c \
	src/drivers/gpu/xe/display/cursor.c \
	src/drivers/gpu/xe/display/backlight.c \
	src/drivers/gpu/xe/display/vbt.c \
	src/drivers/gpu/xe/display/ports.c \
	src/drivers/gpu/xe/display/dp-aux.c \
	src/drivers/gpu/xe/display/dp.c \
	src/drivers/gpu/xe/display/cx0.c \
	src/drivers/gpu/xe/display/tc.c \
	src/drivers/gpu/xe/display/firmware-pipes.c \
	src/drivers/gpu/xe/display/gmbus.c \
	src/drivers/gpu/xe/display/hdmi.c \
	src/drivers/gpu/xe/display/connector.c \
	src/drivers/gpu/xe/display/cdclk.c \
	src/drivers/gpu/xe/display/pipe.c \
	src/drivers/gpu/xe/display/outputs.c \
	src/drivers/gpu/xe/display/planes.c \
	src/drivers/gpu/xe/display/overlay.c \
	src/drivers/gpu/xe/compiler/compile.c \
	src/drivers/gpu/xe/compiler/eu.c \
	src/drivers/gpu/xe/vk/vk-batch.c \
	src/drivers/gpu/xe/vk/vk-blit.c \
	src/drivers/gpu/xe/vk/vk-command-gfx.c \
	src/drivers/gpu/xe/vk/vk-command.c \
	src/drivers/gpu/xe/vk/vk-compute-run.c \
	src/drivers/gpu/xe/vk/vk-compute.c \
	src/drivers/gpu/xe/vk/vk-descriptor.c \
	src/drivers/gpu/xe/vk/vk-dispatch.c \
	src/drivers/gpu/xe/vk/vk-draw.c \
	src/drivers/gpu/xe/vk/vk-fence.c \
	src/drivers/gpu/xe/vk/vk-forget.c \
	src/drivers/gpu/xe/vk/vk-format.c \
	src/drivers/gpu/xe/vk/vk-gen.c \
	src/drivers/gpu/xe/vk/vk-image.c \
	src/drivers/gpu/xe/vk/vk-instance.c \
	src/drivers/gpu/xe/vk/vk-math.c \
	src/drivers/gpu/xe/vk/vk-memory.c \
	src/drivers/gpu/xe/vk/vk-object.c \
	src/drivers/gpu/xe/vk/vk-objects.c \
	src/drivers/gpu/xe/vk/vk-pipeline-prepare.c \
	src/drivers/gpu/xe/vk/vk-pipeline.c \
	src/drivers/gpu/xe/vk/vk-push.c \
	src/drivers/gpu/xe/vk/vk-query.c \
	src/drivers/gpu/xe/vk/vk-render-pass.c \
	src/drivers/gpu/xe/vk/vk-reply.c \
	src/drivers/gpu/xe/vk/vk-run.c \
	src/drivers/gpu/xe/vk/vk-session.c \
	src/drivers/gpu/xe/vk/vk-state.c \
	src/drivers/gpu/xe/vk/vk-surface.c \
	src/drivers/gpu/xe/vk/vk-sync.c \
	src/drivers/gpu/xe/vk/vk-texture.c \
	src/drivers/gpu/xe/vk/vk-transport.c \
	src/drivers/gpu/xe/vk/vk-video-h264-tables.c \
	src/drivers/gpu/xe/vk/vk-video-h265.c \
	src/drivers/gpu/xe/vk/vk-video-hcp.c \
	src/drivers/gpu/xe/vk/vk-video-mfx.c \
	src/drivers/gpu/xe/vk/vk-video-vdenc.c \
	src/drivers/gpu/xe/vk/vk-video-wire.c \
	src/drivers/gpu/xe/vk/vk-video.c \
	src/drivers/gpu/xe/vk/vk.c
KERN_REQ_FIRMWARE += xe-firmware
endif

# [NVIDIA RTX GPU Driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_NVRTX)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_NVRTX=1
KERN_SOURCES += \
	src/drivers/gpu/nvrtx/nvrtx.c \
	src/drivers/gpu/nvrtx/discover.c \
	src/drivers/gpu/nvrtx/identify.c \
	src/drivers/gpu/nvrtx/elect.c \
	src/drivers/gpu/nvrtx/stage.c \
	src/drivers/gpu/nvrtx/products.c \
	src/drivers/gpu/nvrtx/wire.c \
	src/drivers/gpu/nvrtx/image.c \
	src/drivers/gpu/nvrtx/layout.c \
	src/drivers/gpu/nvrtx/radix3.c \
	src/drivers/gpu/nvrtx/queue.c \
	src/drivers/gpu/nvrtx/vbios.c \
	src/drivers/gpu/nvrtx/hold.c \
	src/drivers/gpu/nvrtx/file.c \
	src/drivers/gpu/nvrtx/memory.c \
	src/drivers/gpu/nvrtx/rom.c \
	src/drivers/gpu/nvrtx/gsp.c \
	src/drivers/gpu/nvrtx/falcon.c \
	src/drivers/gpu/nvrtx/boot.c \
	src/drivers/gpu/nvrtx/records.c \
	src/drivers/gpu/nvrtx/rpc.c \
	src/drivers/gpu/nvrtx/mmu.c \
	src/drivers/gpu/nvrtx/objects.c \
	src/drivers/gpu/nvrtx/channel.c \
	src/drivers/gpu/nvrtx/gr.c \
	src/drivers/gpu/nvrtx/compute.c \
	src/drivers/gpu/nvrtx/draw-push.c \
	src/drivers/gpu/nvrtx/draw.c \
	src/drivers/gpu/nvrtx/heap.c \
	src/drivers/gpu/nvrtx/space.c \
	src/drivers/gpu/nvrtx/vram.c \
	src/drivers/gpu/nvrtx/fault.c \
	src/drivers/gpu/nvrtx/compute-launch.c \
	src/drivers/gpu/nvrtx/runtime.c \
	src/drivers/gpu/nvrtx/vk-node.c \
	src/drivers/gpu/nvrtx/work-records.c \
	src/drivers/gpu/nvrtx/work.c \
	src/drivers/gpu/nvrtx/recover.c \
	src/drivers/gpu/nvrtx/nvdec-records.c \
	src/drivers/gpu/nvrtx/nvdec-vp9.c \
	src/drivers/gpu/nvrtx/nvdec.c \
	src/drivers/gpu/nvrtx/nvenc-records.c \
	src/drivers/gpu/nvrtx/nvenc.c \
	src/drivers/gpu/nvrtx/nvenc-test.c \
	src/drivers/gpu/nvrtx/perf.c \
	src/drivers/gpu/nvrtx/node.c \
	src/drivers/gpu/nvrtx/display/present.c \
	src/drivers/gpu/nvrtx/display/cursor.c \
	src/drivers/gpu/nvrtx/share.c \
	src/drivers/gpu/nvrtx/display/display.c \
	src/drivers/gpu/nvrtx/display/disp-records.c \
	src/drivers/gpu/nvrtx/display/disp-first.c \
	src/drivers/gpu/nvrtx/display/scanout.c \
	src/drivers/gpu/nvrtx/display/dp-format.c \
	src/drivers/gpu/nvrtx/display/dp-link.c \
	src/drivers/gpu/nvrtx/display/hotplug.c \
	src/drivers/gpu/nvrtx/compiler/sm75/encode.c \
	src/drivers/gpu/nvrtx/compiler/sm75/operands.c \
	src/drivers/gpu/nvrtx/compiler/sm75/schedule.c \
	src/drivers/gpu/nvrtx/compiler/sm75/compile.c \
	src/drivers/gpu/nvrtx/compiler/sm75/registers.c \
	src/drivers/gpu/nvrtx/compiler/sm75/lower.c \
	src/drivers/gpu/nvrtx/compiler/sm75/lower-divide.c \
	src/drivers/gpu/nvrtx/compiler/sm75/lower-memory.c \
	src/drivers/gpu/nvrtx/compiler/sm75/lower-graphics.c \
	src/drivers/gpu/nvrtx/vk/vk-object.c \
	src/drivers/gpu/nvrtx/vk/vk-session.c \
	src/drivers/gpu/nvrtx/vk/vk-stream.c \
	src/drivers/gpu/nvrtx/vk/vk-dispatch.c \
	src/drivers/gpu/nvrtx/vk/vk-device.c \
	src/drivers/gpu/nvrtx/vk/vk-reply.c \
	src/drivers/gpu/nvrtx/vk/vk-memory.c \
	src/drivers/gpu/nvrtx/vk/vk-resource.c \
	src/drivers/gpu/nvrtx/vk/vk-layout.c \
	src/drivers/gpu/nvrtx/vk/vk-target.c \
	src/drivers/gpu/nvrtx/vk/vk-pipeline.c \
	src/drivers/gpu/nvrtx/vk/vk-command.c \
	src/drivers/gpu/nvrtx/vk/vk-record.c \
	src/drivers/gpu/nvrtx/vk/vk-execute.c \
	src/drivers/gpu/nvrtx/vk/vk-queue.c \
	src/drivers/gpu/nvrtx/vk/exec-push.c \
	src/drivers/gpu/nvrtx/vk/exec-copy.c \
	src/drivers/gpu/nvrtx/vk/vk-video.c \
	src/drivers/gpu/nvrtx/vk/vk-video-h264.c \
	src/drivers/gpu/nvrtx/vk/vk-video-h265.c \
	src/drivers/gpu/nvrtx/vk/vk-video-vp9.c
KERN_MANPAGES += nvrtx
KERN_REQ_FIRMWARE += nvidia-gsp-firmware
endif

# [AMD RDNA GPU driver]
ifeq ($(CONFIG_DRIVER_PCI_AMDRDNA),y)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_AMDRDNA=1
KERN_SOURCES += \
	src/drivers/gpu/amdrdna/amdrdna.c \
	src/drivers/gpu/amdrdna/stage.c \
	src/drivers/gpu/amdrdna/mmio.c \
	src/drivers/gpu/amdrdna/identify.c \
	src/drivers/gpu/amdrdna/readout.c \
	src/drivers/gpu/amdrdna/vbios.c \
	src/drivers/gpu/amdrdna/control.c \
	src/drivers/gpu/amdrdna/bytes.c \
	src/drivers/gpu/amdrdna/block-table.c \
	src/drivers/gpu/amdrdna/boot-database.c \
	src/drivers/gpu/amdrdna/vbios-table.c \
	src/drivers/gpu/amdrdna/layout.c \
	src/drivers/gpu/amdrdna/products.c \
	src/drivers/gpu/amdrdna/bytecode.c \
	src/drivers/gpu/amdrdna/edid.c \
	src/drivers/gpu/amdrdna/sink.c \
	src/drivers/gpu/amdrdna/dp-format.c \
	src/drivers/gpu/amdrdna/dp-aux.c \
	src/drivers/gpu/amdrdna/dp-train.c \
	src/drivers/gpu/amdrdna/dp-link.c \
	src/drivers/gpu/amdrdna/display-command.c \
	src/drivers/gpu/amdrdna/relight.c \
	src/drivers/gpu/amdrdna/mode-plan.c \
	src/drivers/gpu/amdrdna/modeset.c \
	src/drivers/gpu/amdrdna/hotplug.c \
	src/drivers/gpu/amdrdna/dcn-registers.c \
	src/drivers/gpu/amdrdna/picture.c \
	src/drivers/gpu/amdrdna/gmc.c \
	src/drivers/gpu/amdrdna/ih.c \
	src/drivers/gpu/amdrdna/span-pool.c \
	src/drivers/gpu/amdrdna/hub-registers.c \
	src/drivers/gpu/amdrdna/vm-format.c \
	src/drivers/gpu/amdrdna/interrupt-format.c \
	src/drivers/gpu/amdrdna/firmware-format.c \
	src/drivers/gpu/amdrdna/psp-format.c \
	src/drivers/gpu/amdrdna/thermal-format.c \
	src/drivers/gpu/amdrdna/firmware.c \
	src/drivers/gpu/amdrdna/training.c \
	src/drivers/gpu/amdrdna/psp.c \
	src/drivers/gpu/amdrdna/smu.c \
	src/drivers/gpu/amdrdna/display-memory.c \
	src/drivers/gpu/amdrdna/command-format.c \
	src/drivers/gpu/amdrdna/queue-format.c \
	src/drivers/gpu/amdrdna/settings.c \
	src/drivers/gpu/amdrdna/check-program.c \
	src/drivers/gpu/amdrdna/cp.c \
	src/drivers/gpu/amdrdna/sdma.c \
	src/drivers/gpu/amdrdna/engines.c \
	src/drivers/gpu/amdrdna/context-pool.c \
	src/drivers/gpu/amdrdna/space.c \
	src/drivers/gpu/amdrdna/node.c \
	src/drivers/gpu/amdrdna/runtime.c \
	src/drivers/gpu/amdrdna/vk-node.c \
	src/drivers/gpu/amdrdna/sessions.c \
	src/drivers/gpu/amdrdna/display-format.c \
	src/drivers/gpu/amdrdna/display.c \
	src/drivers/gpu/amdrdna/present.c \
	src/drivers/gpu/amdrdna/reset.c \
	src/drivers/gpu/amdrdna/reset-display.c \
	src/drivers/gpu/amdrdna/reset-format.c \
	src/drivers/gpu/amdrdna/compiler/gfx10-compile.c \
	src/drivers/gpu/amdrdna/compiler/gfx10-encode.c \
	src/drivers/gpu/amdrdna/compiler/gfx10-wait.c \
	src/drivers/gpu/amdrdna/compiler/gfx10-program.c \
	src/drivers/gpu/amdrdna/vk/vk-object.c \
	src/drivers/gpu/amdrdna/vk/vk-session.c \
	src/drivers/gpu/amdrdna/vk/vk-stream.c \
	src/drivers/gpu/amdrdna/vk/vk-dispatch.c \
	src/drivers/gpu/amdrdna/vk/vk-device.c \
	src/drivers/gpu/amdrdna/vk/vk-reply.c \
	src/drivers/gpu/amdrdna/vk/vk-memory.c \
	src/drivers/gpu/amdrdna/vk/vk-resource.c \
	src/drivers/gpu/amdrdna/vk/vk-layout.c \
	src/drivers/gpu/amdrdna/vk/vk-target.c \
	src/drivers/gpu/amdrdna/vk/vk-pipeline.c \
	src/drivers/gpu/amdrdna/vk/vk-command.c \
	src/drivers/gpu/amdrdna/vk/vk-record.c \
	src/drivers/gpu/amdrdna/vk/vk-execute.c \
	src/drivers/gpu/amdrdna/vk/vk-queue.c \
	src/drivers/gpu/amdrdna/vk/vk-pm4.c \
	src/drivers/gpu/amdrdna/vk/vk-state.c \
	src/drivers/gpu/amdrdna/vk/vk-descriptor.c \
	src/drivers/gpu/amdrdna/vk/vk-quad.c \
	src/drivers/gpu/amdrdna/vk/vk-float.c \
	src/drivers/gpu/amdrdna/vcn.c \
	src/drivers/gpu/amdrdna/vcn-format.c
KERN_MANPAGES += amdrdna
KERN_REQ_FIRMWARE += amd-navi-firmware
endif

# [RPi4 VideoCore VI GPU driver]
ifeq ($(CONFIG_DRIVER_RPI4_GPU),y)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI4_GPU=1
KERN_SOURCES += \
	src/drivers/gpu/videocore/v3d.c \
	src/drivers/gpu/videocore/v3d-power.c \
	src/drivers/gpu/videocore/v3d-hardware.c \
	src/drivers/gpu/videocore/v3d-job.c \
	src/drivers/gpu/videocore/v3d-memory.c \
	src/drivers/gpu/videocore/attach.c \
	src/drivers/gpu/videocore/stage.c \
	src/drivers/gpu/videocore/mmu.c \
	src/drivers/gpu/videocore/fdt-util.c \
	src/drivers/gpu/videocore/firmware.c \
	src/drivers/gpu/videocore/compiler/qpu.c \
	src/drivers/gpu/videocore/buffer.c \
	src/drivers/gpu/videocore/buffer-pool.c \
	src/drivers/gpu/videocore/share.c \
	src/drivers/gpu/videocore/render-device.c \
	src/drivers/gpu/videocore/render-runtime.c \
	src/drivers/gpu/videocore/render-worker.c \
	src/drivers/gpu/videocore/native-bin.c \
	src/drivers/gpu/videocore/native-pass.c \
	src/drivers/gpu/videocore/native-colour.c \
	src/drivers/gpu/videocore/native-shader.c \
	src/drivers/gpu/videocore/native-texture.c \
	src/drivers/gpu/videocore/native-miptree.c \
	src/drivers/gpu/videocore/native-storage.c \
	src/drivers/gpu/videocore/native-viewport.c \
	src/drivers/gpu/videocore/display/display.c \
	src/drivers/gpu/videocore/display/display-program.c \
	src/drivers/gpu/videocore/display/display-start.c \
	src/drivers/gpu/videocore/display/display-execute.c \
	src/drivers/gpu/videocore/display/display-flip.c \
	src/drivers/gpu/videocore/display/display-device.c \
	src/drivers/gpu/videocore/display/display-irq.c \
	src/drivers/gpu/videocore/display/readout.c \
	src/drivers/gpu/videocore/display/list.c \
	src/drivers/gpu/videocore/compiler/shader.c \
	src/drivers/gpu/videocore/compiler/shader-analyze.c \
	src/drivers/gpu/videocore/compiler/shader-lower.c \
	src/drivers/gpu/videocore/compiler/shader-output.c \
	src/drivers/gpu/videocore/compiler/shader-schedule.c \
	src/drivers/gpu/videocore/vk/vulkan-object.c \
	src/drivers/gpu/videocore/vk/vulkan-session.c \
	src/drivers/gpu/videocore/vk/vulkan-stream.c \
	src/drivers/gpu/videocore/vk/vulkan-dispatch.c \
	src/drivers/gpu/videocore/vk/vulkan-device.c \
	src/drivers/gpu/videocore/vk/vulkan-sync.c \
	src/drivers/gpu/videocore/vk/vulkan-queue.c \
	src/drivers/gpu/videocore/vk/vulkan-query.c \
	src/drivers/gpu/videocore/vk/vulkan-memory.c \
	src/drivers/gpu/videocore/vk/vulkan-resource.c \
	src/drivers/gpu/videocore/vk/vulkan-input.c \
	src/drivers/gpu/videocore/vk/vulkan-layout.c \
	src/drivers/gpu/videocore/vk/vulkan-layout-compat.c \
	src/drivers/gpu/videocore/vk/vulkan-descriptor-pool.c \
	src/drivers/gpu/videocore/vk/vulkan-descriptor-sets.c \
	src/drivers/gpu/videocore/vk/vulkan-descriptor-update.c \
	src/drivers/gpu/videocore/vk/vulkan-target.c \
	src/drivers/gpu/videocore/vk/vulkan-pipeline-build.c \
	src/drivers/gpu/videocore/vk/vulkan-pipeline-state.c \
	src/drivers/gpu/videocore/vk/vulkan-pipeline.c \
	src/drivers/gpu/videocore/vk/vulkan-pipeline-decode.c \
	src/drivers/gpu/videocore/vk/vulkan-command-pool.c \
	src/drivers/gpu/videocore/vk/vulkan-command-batch.c \
	src/drivers/gpu/videocore/vk/vulkan-command-buffer.c \
	src/drivers/gpu/videocore/vk/vulkan-barrier.c \
	src/drivers/gpu/videocore/vk/vulkan-barrier-decode.c \
	src/drivers/gpu/videocore/vk/vulkan-barrier-validate.c \
	src/drivers/gpu/videocore/vk/vulkan-record.c \
	src/drivers/gpu/videocore/vk/vulkan-record-decode.c \
	src/drivers/gpu/videocore/vk/vulkan-record-validate.c \
	src/drivers/gpu/videocore/vk/vulkan-draw.c \
	src/drivers/gpu/videocore/vk/vulkan-draw-validate.c \
	src/drivers/gpu/videocore/vk/vulkan-prepared.c \
	src/drivers/gpu/videocore/vk/vulkan-uniform.c \
	src/drivers/gpu/videocore/vk/vulkan-native-draw.c \
	src/drivers/gpu/videocore/vk/vulkan-native-bin.c \
	src/drivers/gpu/videocore/vk/vulkan-native-pass.c \
	src/drivers/gpu/videocore/vk/vulkan-native-execute.c \
	src/drivers/gpu/videocore/vk/vulkan-native-job.c \
	src/drivers/gpu/videocore/vk/vulkan-buffer-copy.c \
	src/drivers/gpu/videocore/vk/vulkan-transfer.c \
	src/drivers/gpu/videocore/vk/vulkan-native-image.c \
	src/drivers/gpu/videocore/vk/vulkan-video.c
KERN_MANPAGES += rpi4-gpu
endif

# [RPi5 VideoCore VII GPU driver]
ifeq ($(CONFIG_DRIVER_RPI5_GPU),y)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI5_GPU=1
KERN_SOURCES += \
	src/drivers/gpu/videocore/v3d71.c \
	src/drivers/gpu/videocore/v3d71-firmware.c \
	src/drivers/gpu/videocore/v3d71-hardware.c \
	src/drivers/gpu/videocore/v3d71-job.c \
	src/drivers/gpu/videocore/v3d-memory.c \
	src/drivers/gpu/videocore/stage.c \
	src/drivers/gpu/videocore/fdt-util.c \
	src/drivers/gpu/videocore/mmu.c \
	src/drivers/gpu/videocore/buffer.c \
	src/drivers/gpu/videocore/buffer-pool.c \
	src/drivers/gpu/videocore/attach71.c \
	src/drivers/gpu/videocore/share.c \
	src/drivers/gpu/videocore/render-device.c \
	src/drivers/gpu/videocore/render-runtime.c \
	src/drivers/gpu/videocore/render-worker.c \
	src/drivers/gpu/videocore/hevc-decoder.c \
	src/drivers/gpu/videocore/native-colour.c \
	src/drivers/gpu/videocore/native-miptree.c \
	src/drivers/gpu/videocore/native-storage.c \
	src/drivers/gpu/videocore/native71-bin.c \
	src/drivers/gpu/videocore/native71-pass.c \
	src/drivers/gpu/videocore/native71-shader.c \
	src/drivers/gpu/videocore/native71-texture.c \
	src/drivers/gpu/videocore/native71-viewport.c \
	src/drivers/gpu/videocore/display/hvs6.c \
	src/drivers/gpu/videocore/display/hvs6-flip.c \
	src/drivers/gpu/videocore/display/display-device.c \
	src/drivers/gpu/videocore/compiler/qpu71.c \
	src/drivers/gpu/videocore/compiler/shader.c \
	src/drivers/gpu/videocore/compiler/shader-analyze.c \
	src/drivers/gpu/videocore/compiler/shader71-lower.c \
	src/drivers/gpu/videocore/compiler/shader71-output.c \
	src/drivers/gpu/videocore/compiler/shader71-schedule.c \
	src/drivers/gpu/videocore/vk/vulkan-object.c \
	src/drivers/gpu/videocore/vk/vulkan-session.c \
	src/drivers/gpu/videocore/vk/vulkan-stream.c \
	src/drivers/gpu/videocore/vk/vulkan-dispatch.c \
	src/drivers/gpu/videocore/vk/vulkan-device.c \
	src/drivers/gpu/videocore/vk/vulkan-sync.c \
	src/drivers/gpu/videocore/vk/vulkan-queue.c \
	src/drivers/gpu/videocore/vk/vulkan-query.c \
	src/drivers/gpu/videocore/vk/vulkan-memory.c \
	src/drivers/gpu/videocore/vk/vulkan-resource.c \
	src/drivers/gpu/videocore/vk/vulkan-input.c \
	src/drivers/gpu/videocore/vk/vulkan-layout.c \
	src/drivers/gpu/videocore/vk/vulkan-layout-compat.c \
	src/drivers/gpu/videocore/vk/vulkan-descriptor-pool.c \
	src/drivers/gpu/videocore/vk/vulkan-descriptor-sets.c \
	src/drivers/gpu/videocore/vk/vulkan-descriptor-update.c \
	src/drivers/gpu/videocore/vk/vulkan-target.c \
	src/drivers/gpu/videocore/vk/vulkan-pipeline-build.c \
	src/drivers/gpu/videocore/vk/vulkan-pipeline-state.c \
	src/drivers/gpu/videocore/vk/vulkan-pipeline.c \
	src/drivers/gpu/videocore/vk/vulkan-pipeline-decode.c \
	src/drivers/gpu/videocore/vk/vulkan-command-pool.c \
	src/drivers/gpu/videocore/vk/vulkan-command-batch.c \
	src/drivers/gpu/videocore/vk/vulkan-command-buffer.c \
	src/drivers/gpu/videocore/vk/vulkan-barrier.c \
	src/drivers/gpu/videocore/vk/vulkan-barrier-decode.c \
	src/drivers/gpu/videocore/vk/vulkan-barrier-validate.c \
	src/drivers/gpu/videocore/vk/vulkan-record.c \
	src/drivers/gpu/videocore/vk/vulkan-record-decode.c \
	src/drivers/gpu/videocore/vk/vulkan-record-validate.c \
	src/drivers/gpu/videocore/vk/vulkan-draw.c \
	src/drivers/gpu/videocore/vk/vulkan-draw-validate.c \
	src/drivers/gpu/videocore/vk/vulkan-prepared.c \
	src/drivers/gpu/videocore/vk/vulkan-uniform.c \
	src/drivers/gpu/videocore/vk/vulkan-native-draw.c \
	src/drivers/gpu/videocore/vk/vulkan-native-bin.c \
	src/drivers/gpu/videocore/vk/vulkan-native-pass.c \
	src/drivers/gpu/videocore/vk/vulkan-native-execute.c \
	src/drivers/gpu/videocore/vk/vulkan-native-job.c \
	src/drivers/gpu/videocore/vk/vulkan-buffer-copy.c \
	src/drivers/gpu/videocore/vk/vulkan-transfer.c \
	src/drivers/gpu/videocore/vk/vulkan-native-image.c \
	src/drivers/gpu/videocore/vk/vulkan-video-hevc.c \
	src/drivers/gpu/videocore/vk/vulkan-video-hevc-slice.c
KERN_MANPAGES += rpi5-gpu
endif

# [Vision Five 2 Imagination PowerVR GPU and VPU driver]
ifneq ($(filter y,$(CONFIG_DRIVER_VF2_GPU_VPU)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_VF2_GPU_VPU=1
KERN_SOURCES += \
	src/drivers/platform/visionfive2/vf2-gpu.c \
	src/drivers/platform/visionfive2/vf2-pmu.c \
	src/drivers/platform/visionfive2/vf2-vpu.c \
	src/drivers/gpu/powervr/powervr.c \
	src/drivers/gpu/powervr/firmware-image.c \
	src/drivers/gpu/powervr/mips-table.c \
	src/drivers/gpu/powervr/retry.c \
	src/drivers/gpu/powervr/stage.c \
	src/drivers/gpu/powervr/stage-log.c \
	src/drivers/gpu/powervr/firmware-memory.c \
	src/drivers/gpu/powervr/firmware-file.c \
	src/drivers/gpu/powervr/firmware-boot.c \
	src/drivers/gpu/powervr/firmware-hwr.c \
	src/drivers/gpu/powervr/commands.c \
	src/drivers/gpu/powervr/coherency.c \
	src/drivers/gpu/powervr/gpu-mmu.c \
	src/drivers/gpu/powervr/render.c \
	src/drivers/gpu/powervr/render-queue.c \
	src/drivers/gpu/powervr/render-kick-layout.c \
	src/drivers/gpu/powervr/render-sr-program.c \
	src/drivers/gpu/powervr/render-context.c \
	src/drivers/gpu/powervr/render-command.c \
	src/drivers/gpu/powervr/render-job.c \
	src/drivers/gpu/powervr/transfer-context.c \
	src/drivers/gpu/powervr/transfer-job.c \
	src/drivers/gpu/powervr/render-target-layout.c \
	src/drivers/gpu/powervr/render-target.c \
	src/drivers/gpu/powervr/compiler/usc-encode.c \
	src/drivers/gpu/powervr/compiler/pds-encode.c \
	src/drivers/gpu/powervr/compute-program.c \
	src/drivers/gpu/powervr/fixed-area.c \
	src/drivers/gpu/powervr/render-runtime.c \
	src/drivers/gpu/powervr/image-state.c \
	src/drivers/gpu/powervr/descriptor-set.c \
	src/drivers/gpu/powervr/data-program.c \
	src/drivers/gpu/powervr/render-program.c \
	src/drivers/gpu/powervr/transfer-program.c \
	src/drivers/gpu/powervr/render-load-program.c \
	src/drivers/gpu/powervr/render-pass.c \
	src/drivers/gpu/powervr/render-draw.c \
	src/drivers/gpu/powervr/render-depth.c \
	src/drivers/gpu/powervr/video-state.c \
	src/drivers/gpu/powervr/display/display.c \
	src/drivers/gpu/powervr/display/dc8200.c \
	src/drivers/gpu/powervr/display/dc8200-adopt.c \
	src/drivers/gpu/powervr/display/dc8200-flip.c \
	src/drivers/gpu/powervr/display/dc8200-hdmi.c \
	src/drivers/gpu/powervr/display/dc8200-mode.c \
	src/drivers/gpu/powervr/compiler/shader-spirv.c \
	src/drivers/gpu/powervr/compiler/shader-spirv-interface.c \
	src/drivers/gpu/powervr/compiler/shader-spirv-control.c \
	src/drivers/gpu/powervr/compiler/shader-spirv-instruction.c \
	src/drivers/gpu/powervr/compiler/shader-backend.c \
	src/drivers/gpu/powervr/vk/vk-object.c \
	src/drivers/gpu/powervr/vk/vk-stream.c \
	src/drivers/gpu/powervr/vk/vk-device.c \
	src/drivers/gpu/powervr/vk/vk-memory.c \
	src/drivers/gpu/powervr/vk/vk-image.c \
	src/drivers/gpu/powervr/vk/vk-layout.c \
	src/drivers/gpu/powervr/vk/vk-command.c \
	src/drivers/gpu/powervr/vk/vk-queue.c \
	src/drivers/gpu/powervr/vk/vk-pass.c \
	src/drivers/gpu/powervr/vk/vk-transfer.c \
	src/drivers/gpu/powervr/vk/vk-query.c \
	src/drivers/gpu/powervr/vk/vk-video.c \
	src/drivers/gpu/powervr/vk/vk-video-h265.c \
	src/drivers/gpu/powervr/vk/vk-draw.c \
	src/drivers/vpu/wave5-core.c \
	src/drivers/vpu/wave5-decode.c \
	src/drivers/vpu/wave5-video.c \
	src/drivers/vpu/vpu-bits.c \
	src/drivers/vpu/vpu-h264-ps.c \
	src/drivers/vpu/vpu-h265-ps.c \
	src/drivers/vpu/vpu-slots.c
KERN_MANPAGES += vf2-gpu
KERN_REQ_FIRMWARE += powervr-firmware wave511-firmware
endif

# [GHCI GPU driver]
# The driver, for a PCI function or a device tree node or both.
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_GHCI) $(CONFIG_DRIVER_FDT_GHCI)),)
KERN_SOURCES += \
	src/drivers/gpu/ghci/ghci.c

# The PCI binding.
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_GHCI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_GHCI=1
KERN_SOURCES += \
	src/drivers/gpu/ghci/pci-attach.c
endif

# The device tree binding.
ifneq ($(filter y,$(CONFIG_DRIVER_FDT_GHCI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_FDT_GHCI=1
KERN_SOURCES += \
	src/drivers/gpu/ghci/fdt-attach.c
endif

KERN_SOURCES += \
	src/drivers/gpu/ghci/cp.c \
	src/drivers/gpu/ghci/recover.c \
	src/drivers/gpu/ghci/service.c \
	src/drivers/gpu/ghci/memory.c \
	src/drivers/gpu/ghci/check.c \
	src/drivers/gpu/ghci/caps.c \
	src/drivers/gpu/ghci/cmd.c \
	src/drivers/gpu/ghci/vm.c \
	src/drivers/gpu/ghci/range.c \
	src/drivers/gpu/ghci/share.c \
	src/drivers/gpu/ghci/isa.c \
	src/drivers/gpu/ghci/jobs.c \
	src/drivers/gpu/ghci/capset.c \
	src/drivers/gpu/ghci/display.c \
	src/drivers/gpu/ghci/display-scan.c \
	src/drivers/gpu/ghci/compiler/gsi1-compile.c \
	src/drivers/gpu/ghci/compiler/gsi1-encode.c \
	src/drivers/gpu/ghci/compiler/gsi1-io.c \
	src/drivers/gpu/ghci/compiler/gsi1-memory.c \
	src/drivers/gpu/ghci/compiler/gsi1-texture.c \
	src/drivers/gpu/ghci/compiler/gsi1-image.c \
	src/drivers/gpu/ghci/compiler/gsi1-schedule.c \
	src/drivers/gpu/ghci/compiler/gsi1-spill.c \
	src/drivers/gpu/ghci/vk/vk-node.c \
	src/drivers/gpu/ghci/vk/vk-stream.c \
	src/drivers/gpu/ghci/vk/vk-dispatch.c \
	src/drivers/gpu/ghci/vk/vk-object.c \
	src/drivers/gpu/ghci/vk/vk-reply.c \
	src/drivers/gpu/ghci/vk/vk-caps.c \
	src/drivers/gpu/ghci/vk/vk-format.c \
	src/drivers/gpu/ghci/vk/vk-device.c \
	src/drivers/gpu/ghci/vk/vk-memory.c \
	src/drivers/gpu/ghci/vk/vk-command.c \
	src/drivers/gpu/ghci/vk/vk-queue.c \
	src/drivers/gpu/ghci/vk/vk-layout.c \
	src/drivers/gpu/ghci/vk/vk-pipeline.c \
	src/drivers/gpu/ghci/vk/vk-pass.c \
	src/drivers/gpu/ghci/vk/vk-execute.c \
	src/drivers/gpu/ghci/vk/vk-meta.c
ifneq ($(filter y,$(CONFIG_GPU_NATIVE_COMPUTE)),)
KERN_SOURCES += src/drivers/gpu/ghci/vk/vk-native.c
endif
KERN_MANPAGES += ghci
endif

# [Venus GPU Driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_VENUS)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_VENUS=1
KERN_SOURCES += \
	src/drivers/gpu/venus/transport.c \
	src/drivers/gpu/venus/venus.c \
	src/drivers/gpu/venus/display.c \
	src/drivers/gpu/venus/share.c
KERN_MANPAGES += venus
endif

# [Boot Linear Framebuffer driver]
ifneq ($(filter y,$(CONFIG_DRIVER_GRAPHICS_BOOTLFB)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_GRAPHICS_BOOTLFB=1
KERN_SOURCES += \
	src/drivers/generic/graphics-device.c \
	src/drivers/generic/boot-fb.c \
	src/drivers/generic/fb-text.c \
	bootloader/common/gallant-font.c \
	src/drivers/generic/text-draw.c
KERN_MANPAGES += graphics-bootlfb
endif

# [PC/AT VGA driver]
ifneq ($(filter y,$(CONFIG_DRIVER_GRAPHICS_PCAT)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_GRAPHICS_PCAT=1
KERN_SOURCES += \
	src/drivers/platform/pcat/graphics/pcat-graphics.c \
	src/drivers/platform/pcat/graphics/backend.c \
	src/drivers/platform/pcat/graphics/font.c \
	src/drivers/platform/pcat/graphics/text.c \
	src/drivers/platform/pcat/graphics/early-screen.c \
	src/drivers/platform/pcat/graphics/splash.c \
	bootloader/common/gallant-font.c \
	src/drivers/generic/text-draw.c
KERN_MANPAGES += graphics-pcat
endif

# [PC-98 GDC driver]
ifneq ($(filter y,$(CONFIG_DRIVER_GRAPHICS_PC98)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_GRAPHICS_PC98=1
KERN_SOURCES += \
	src/drivers/platform/pc98/graphics/pc98-graphics.c \
	src/drivers/platform/pc98/graphics/backend.c \
	src/drivers/platform/pc98/graphics/text.c \
	src/drivers/platform/pc98/graphics/display-auto.c \
	src/drivers/platform/pc98/graphics/display-gdc.c \
	src/drivers/platform/pc98/graphics/display-cirrus.c \
	src/drivers/platform/pc98/graphics/display-glyph.c \
	src/drivers/platform/pc98/graphics/jisx0208.c
KERN_MANPAGES += graphics-pc98
endif

# [Audio Core]
ifneq ($(filter y,$(CONFIG_DRIVER_AUDIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_AUDIO=1
KERN_SOURCES += \
	src/drivers/audio/audio.c
KERN_MANPAGES += audio
endif

# [Intel HD Audio driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_HDA)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_HDA=1
KERN_SOURCES += \
	src/drivers/pci/pci-hda.c
KERN_MANPAGES += hda
endif

# [Intel ACE SoundWire audio driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_ACE)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_ACE=1
KERN_SOURCES += \
	src/drivers/audio/ace/ace-acpi.c \
	src/drivers/audio/ace/ace-audio.c \
	src/drivers/audio/ace/ace-caps.c \
	src/drivers/audio/ace/ace-ctrl.c \
	src/drivers/audio/ace/ace-dsd.c \
	src/drivers/audio/ace/ace-fn-table.c \
	src/drivers/audio/ace/ace-fn.c \
	src/drivers/audio/ace/ace-fw.c \
	src/drivers/audio/ace/ace-io.c \
	src/drivers/audio/ace/ace-nhlt.c \
	src/drivers/audio/ace/ace-pci.c \
	src/drivers/audio/ace/ace-sdwshim.c \
	src/drivers/audio/ace/ace-setup.c \
	src/drivers/audio/ace/ace-stream.c \
	src/drivers/audio/ace/cs35l56-cal.c \
	src/drivers/audio/ace/cs35l56-fn.c \
	src/drivers/audio/ace/cs35l56-wmfw.c \
	src/drivers/audio/ace/cs35l56.c \
	src/drivers/audio/ace/cs42l43-fn.c \
	src/drivers/audio/ace/cs42l43-seq.c \
	src/drivers/audio/ace/cs42l43-spi.c \
	src/drivers/audio/ace/cs42l43.c \
	src/drivers/audio/ace/sdw-alloc.c \
	src/drivers/audio/ace/sdw-bus.c \
	src/drivers/audio/ace/sdw-cdns.c \
	src/drivers/audio/ace/sdw-cmd.c \
	src/drivers/audio/ace/sdw-port.c
KERN_MANPAGES += ace
KERN_REQ_FIRMWARE += cirrus-audio-firmware
endif

# [RPi4 PWM Audio driver]
ifneq ($(filter y,$(CONFIG_DRIVER_RPI4_AUDIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI4_AUDIO=1
KERN_SOURCES += \
	src/drivers/platform/rpi4/rpi4-audio.c \
	src/drivers/platform/rpi4/rpi4-audio-ring.c
KERN_MANPAGES += rpi4-audio
endif

# [RPi5 HDMI Audio driver]
ifneq ($(filter y,$(CONFIG_DRIVER_RPI5_HDMI_AUDIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI5_HDMI_AUDIO=1
KERN_SOURCES += \
	src/drivers/platform/rpi5/rpi5-hdmi-audio.c \
	src/drivers/platform/rpi5/rpi5-hdmi-audio-wire.c
KERN_MANPAGES += rpi5-hdmi-audio
endif

# [Vision Five 2 Audio driver]
ifneq ($(filter y,$(CONFIG_DRIVER_VF2_AUDIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_VF2_AUDIO=1
KERN_SOURCES += \
	src/drivers/platform/visionfive2/vf2-pwmdac.c
KERN_MANPAGES += vf2-audio
endif

# [Generic HID driver]
ifneq ($(filter y,$(CONFIG_DRIVER_HID)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_HID=1
KERN_SOURCES += \
	src/drivers/generic/input.c \
	src/drivers/generic/hid-input.c \
	src/drivers/generic/hid-report.c \
	src/drivers/generic/hid-digitizer.c \
	src/drivers/generic/hid-touch.c \
	src/drivers/generic/hidraw.c \
	src/drivers/generic/hidraw-describe.c
KERN_MANPAGES += hid
endif

# [USB Core]
ifneq ($(filter y,$(CONFIG_DRIVER_USB)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB=1
KERN_SOURCES += \
	src/drivers/usb/usb.c
KERN_MANPAGES += usb
endif

# [USB 1.1 OHCI driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_OHCI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_OHCI=1
KERN_SOURCES += \
	src/drivers/pci/pci-ohci.c \
	src/drivers/pci/pci-ohci-td.c
KERN_MANPAGES += ohci
endif

# [USB 1.1 UHCI driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_UHCI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_UHCI=1
KERN_SOURCES += \
	src/drivers/pci/pci-uhci.c
KERN_MANPAGES += uhci
endif

# [USB 2.0 EHCI driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_EHCI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_EHCI=1
KERN_SOURCES += \
	src/drivers/pci/pci-ehci.c
KERN_MANPAGES += ehci
endif

# [USB 3.0 XHCI driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_XHCI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_XHCI=1
KERN_SOURCES += \
	src/drivers/pci/pci-xhci.c \
	src/drivers/pci/pci-xhci-isoch.c
KERN_MANPAGES += xhci
endif

# [USB-C USCI driver]
ifneq ($(filter y,$(CONFIG_DRIVER_TYPEC)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_TYPEC=1
KERN_SOURCES += \
	src/drivers/typec/typec-kern.c \
	src/drivers/typec/typec.c \
	src/drivers/typec/ucsi-acpi.c \
	src/drivers/typec/ucsi.c
KERN_MANPAGES += typec
endif

# [USB Hub driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_HUB)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_HUB=1
KERN_SOURCES += \
	src/drivers/usb/usb-hub.c
KERN_MANPAGES += usb-hub
endif

# [USB Human Interface Device (HID) driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_HID)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_HID=1
KERN_SOURCES += \
	src/drivers/usb/usb-hid.c
KERN_MANPAGES += usb-hid
endif

# [USB Mass Storage Device (MSD) driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_STORAGE)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_STORAGE=1
KERN_SOURCES += \
	src/drivers/usb/usb-storage.c
KERN_MANPAGES += usb-storage
endif

# [USB Attached SCSI Protocol (UASP) driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_UASP)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_UASP=1
KERN_SOURCES += \
	src/drivers/usb/usb-uas.c \
	src/drivers/usb/usb-uas-transport.c \
	src/drivers/usb/usb-uas-disk.c
KERN_MANPAGES += usb-uasp
endif

# [USB Chip Card Interface Device (CCID) driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_CCID)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_CCID=1
KERN_SOURCES += \
	src/drivers/usb/usb-ccid.c \
	src/drivers/usb/usb-ccid-proto.c
KERN_MANPAGES += usb-ccid
endif

# [USB Bluetooth driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_BT)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_BT=1
KERN_SOURCES += \
	src/drivers/usb/usb-bt.c
KERN_MANPAGES += usb-bt
KERN_REQ_FIRMWARE += intelbt-firmware
endif

# [USB Video Class (UVC) driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_UVC)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_UVC=1
KERN_SOURCES += \
	src/drivers/usb/usb-uvc.c \
	src/drivers/usb/usb-uvc-desc.c \
	src/drivers/usb/usb-uvc-stream.c \
	src/drivers/usb/usb-uvc-payload.c
KERN_MANPAGES += usb-uvc
endif

# [USB Audio Class (UAC) driver]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_AUDIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_AUDIO=1
KERN_SOURCES += \
	src/drivers/usb/usb-audio.c \
	src/drivers/usb/usb-audio-desc.c \
	src/drivers/usb/usb-audio-pcm.c \
	src/drivers/usb/usb-audio-stream.c
KERN_MANPAGES += usb-audio
endif

# [USB serial adapters: the common part]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_SERIAL) $(CONFIG_DRIVER_USB_PL2303) $(CONFIG_DRIVER_USB_FTDI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_SERIAL=1
KERN_SOURCES += \
	src/drivers/usb/usb-serial.c \
	src/drivers/usb/usb-serial-fifo.c \
	src/drivers/usb/usb-serial-ids.c
KERN_MANPAGES += usb-serial
endif

# [USB serial adapter: Prolific PL2303]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_PL2303)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_PL2303=1
KERN_SOURCES += \
	src/drivers/usb/usb-pl2303.c \
	src/drivers/usb/usb-pl2303-proto.c
KERN_MANPAGES += usb-pl2303
endif

# [USB serial adapter: FTDI]
ifneq ($(filter y,$(CONFIG_DRIVER_USB_FTDI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_USB_FTDI=1
KERN_SOURCES += \
	src/drivers/usb/usb-ftdi.c \
	src/drivers/usb/usb-ftdi-proto.c
KERN_MANPAGES += usb-ftdi
endif

# [Generic Bluetooth HCI]
ifneq ($(filter y,$(CONFIG_DRIVER_BT)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_BT=1
KERN_SOURCES += \
	src/drivers/generic/bt-hci.c \
	src/drivers/generic/bt-hci-proto.c
KERN_MANPAGES += bt
endif

# [Bluetooth Input Bridge] (/dev/input/bridge)
ifneq ($(filter y,$(CONFIG_DRIVER_INPUT_BRIDGE)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_INPUT_BRIDGE=1 -DCONFIG_INPUT_BRIDGE=1
KERN_SOURCES += \
	src/drivers/generic/input-bridge.c \
	src/drivers/generic/input-bridge-setup.c
KERN_MANPAGES += input-bridge
endif

# [RPi4 Bluetooth driver]
ifneq ($(filter y,$(CONFIG_DRIVER_RPI4_BT)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI4_BT=1
KERN_SOURCES += \
	src/drivers/platform/rpi4/rpi4-bt.c \
	src/drivers/platform/rpi-common/rpi-bt-link.c
KERN_MANPAGES += rpi4-bt
KERN_REQ_FIRMWARE += brcmbt-firmware
endif

# [RPi5 Onboard Bluetooth]
ifneq ($(filter y,$(CONFIG_DRIVER_RPI5_BT)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI5_BT=1
KERN_SOURCES += \
	src/drivers/platform/rpi5/rpi5-bt.c \
	src/drivers/platform/rpi-common/rpi-bt-link.c
KERN_MANPAGES += rpi5-bt
KERN_REQ_FIRMWARE += brcmbt-firmware
endif

# [Kernel Thermal core]
ifneq ($(filter y,$(CONFIG_KERN_THERMAL)),)
KERN_CPPFLAGS += -DCONFIG_KERN_THERMAL=1
KERN_SOURCES += \
	src/kern/power/cpuperf.c \
	src/kern/power/thermal.c \
	src/kern/power/thermal-guard.c \
	src/kern/power/thermal-device.c
ifneq ($(filter y,$(CONFIG_DRIVER_ACPI)),)
KERN_SOURCES += \
	src/drivers/acpi/acpi-thermal.c
endif
KERN_MANPAGES += thermal
endif

# [Desktop Thread Balancer]
ifneq ($(filter y,$(CONFIG_KERN_DESKTOP_BALANCER)),)
KERN_CPPFLAGS += -DCONFIG_KERN_DESKTOP_BALANCER=1
KERN_SOURCES += \
	src/kern/sched/desktop-balancer.c \
	src/kern/sched/desktop-balancer-policy.c \
	src/kern/sched/sched-hint.c
KERN_MANPAGES += desktop-balancer
endif

# [Smart Card driver] (/dev/smartcard)
ifneq ($(filter y,$(CONFIG_DRIVER_SMARTCARD) $(CONFIG_DRIVER_USB_CCID)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_SMARTCARD=1
KERN_SOURCES += \
	src/drivers/generic/smartcard.c
KERN_MANPAGES += smartcard
endif

# [TPM 2.0 driver] (/dev/security)
ifneq ($(filter y,$(CONFIG_DRIVER_TPM)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_TPM=1
KERN_SOURCES += \
	src/drivers/generic/security.c \
	src/drivers/tpm/tpm-acpi.c \
	src/drivers/tpm/tpm-crb.c \
	src/drivers/tpm/tpm-tis.c \
	src/drivers/tpm/tpm2.c
KERN_MANPAGES += security
endif

# [x86 Power Control driver]
ifneq ($(filter y,$(CONFIG_DRIVER_X86_POWER_CONTROL)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_X86_POWER_CONTROL=1
KERN_SOURCES += \
	src/drivers/platform/pcat/cpu-x86/cpux86-hwp.c \
	src/drivers/platform/pcat/cpu-x86/cpux86-pstate.c \
	src/drivers/platform/pcat/cpu-x86/cpux86-power.c \
	src/drivers/platform/pcat/cpu-x86/cpu-x86-control.c
KERN_MANPAGES += x86-power-control
endif

# [RPi5 processor temperature] 
ifneq ($(filter y,$(CONFIG_DRIVER_RPI5_FAN)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_RPI5_FAN=1
KERN_SOURCES += \
	src/drivers/platform/rpi5/rpi5-fan.c
KERN_MANPAGES += rpi5-fan
endif

# [Camera Core (/dev/camN)]
ifneq ($(filter y,$(CONFIG_DRIVER_CAMERA)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_CAMERA=1
KERN_SOURCES += \
	src/drivers/camera/cam.c
KERN_MANPAGES += camera
endif

# [ACPI Core]
ifneq ($(filter y,$(CONFIG_DRIVER_ACPI)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_ACPI=1
KERN_SOURCES += \
	src/drivers/acpi/acpi-dev.c \
	src/drivers/acpi/acpi-ec.c \
	src/drivers/acpi/acpi-event.c \
	src/drivers/acpi/acpi-kern.c \
	src/drivers/acpi/acpi-osc-codec.c \
	src/drivers/acpi/acpi-pci-power.c \
	src/drivers/acpi/acpi-pci-root.c \
	src/drivers/acpi/acpi-power.c \
	src/drivers/acpi/acpi-intel-hid.c \
	src/drivers/acpi/acpi-video.c \
	src/drivers/acpi/acpi-resource.c \
	src/drivers/acpi/acpi-sleep.c \
	src/drivers/acpi/acpi-tables.c \
	src/drivers/acpi/acpi-text.c \
	src/drivers/acpi/acpi-wmi-table.c \
	src/drivers/acpi/acpi-wmi.c \
	src/drivers/acpi/aml-define.c \
	src/drivers/acpi/aml-eval.c \
	src/drivers/acpi/aml-field.c \
	src/drivers/acpi/aml-namespace.c \
	src/drivers/acpi/aml-object.c \
	src/drivers/acpi/aml-operator.c \
	src/drivers/acpi/aml-osi.c \
	src/drivers/acpi/aml-skip.c \
	src/drivers/acpi/aml-stream.c \
	src/drivers/acpi/aml-sync.c \
	src/drivers/acpi/aml-table.c \
	src/drivers/acpi/aml-thread.c
KERN_MANPAGES += acpi
endif

# [I2C Generic Driver]
ifneq ($(filter y,$(CONFIG_DRIVER_I2C)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_I2C=1
KERN_SOURCES += \
	src/drivers/i2c/i2c.c
KERN_MANPAGES += i2c
endif

# [GPIO Generic Driver]
#  - XXX: Not implemented yet
ifneq ($(filter y,$(CONFIG_DRIVER_GPIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_GPIO=1
KERN_SOURCES +=
endif

# [Intel LPSS I2C / AMD I2C driver] (Synopsis DesignWare I2C)
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_LPSS_I2C)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_LPSS_I2C=1
KERN_SOURCES += \
	src/drivers/i2c/lpss-i2c.c
KERN_MANPAGES += lpss-i2c
endif

# [Intel LPSS GPIO driver]
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_LPSS_GPIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_LPSS_GPIO=1
KERN_SOURCES += \
	src/drivers/gpio/intel-gpio.c
KERN_MANPAGES += lpss-gpio
endif

# [AMD GPIO driver]
#  - XXX: Not implemented yet
ifneq ($(filter y,$(CONFIG_DRIVER_PCI_AMD_GPIO)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_PCI_AMD_GPIO=1
KERN_SOURCES +=
endif

# [I2C-HID driver]
ifneq ($(filter y,$(CONFIG_DRIVER_I2C_HID)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_I2C_HID=1
KERN_SOURCES += \
	src/drivers/i2c/i2c-hid.c
KERN_MANPAGES += i2c-hid
endif

# [Dell SMM performance boost]
ifneq ($(filter y,$(CONFIG_DRIVER_DELL_SMM_BOOST)),)
KERN_CPPFLAGS += -DCONFIG_DRIVER_DELL_SMM_BOOST=1
KERN_SOURCES += \
	src/drivers/acpi/acpi-dell-codec.c \
	src/drivers/acpi/acpi-dell.c
KERN_MANPAGES += dell-sm-boost
endif

#
# Settings, debugging and tests
#

# [Small Memory]
ifneq ($(filter y,$(CONFIG_KERN_SMALL_MEMORY)),)
KERN_CPPFLAGS += -DCONFIG_KERN_SMALL_MEMORY=1
endif

# [Kernel Buffer Cache Size]
KERN_CPPFLAGS += -DCONFIG_BUF_CACHE_KIB=$(if $(strip $(CONFIG_BUF_CACHE_KIB)),$(CONFIG_BUF_CACHE_KIB),0)

# Test build
include mk/test-kernel.mk

endif

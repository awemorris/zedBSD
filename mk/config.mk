# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Configurations
#

################################################
# Platform
################################################

PLATFORM                          ?=
ARCHITECTURE                      ?=
BOARD                             ?=
VARIANT                           ?=

################################################
# Boot
################################################

# [Development]
#  - Description: Add development headers to the rootfs.
CONFIG_ROOTFS_DEVELOPMENT         ?= n

# [Boot Splash]
#  - Description: Keep the firmware's logo on the screen and turn dots over it (x86_64 UEFI images).
CONFIG_BOOT_SPLASH                ?= n

# [Quiet Boot]
#  - Description: Suppress boot messages.
CONFIG_QUIET_BOOT                 ?= n

# [Graphical Login]
#  - Description: Start desktop automatically.
CONFIG_GRAPHICAL_LOGIN            ?= n

################################################
# 0. Bus
################################################

########################
# Framework
########################

# [PCI Core]
#  - Description: Enable PCI core.
CONFIG_DRIVER_PCI                 ?= n

# [USB Core]
#  - Description: Enable USB core.
CONFIG_DRIVER_USB                 ?= n

################################################
# Storage
################################################

########################
# Drivers
########################

# [NVMe driver]
#  - Description: Enable NVMe driver.
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_NVME            ?= n

# [SATA AHCI driver]
#  - Description: Enable SATA AHCI driver.
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_AHCI            ?= n

# [Intel VMD driver]
#  - Description: Enable Intel VMD SATA driver.
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_VMD             ?= n

# [ACPI SDHCI driver]
#  - Description: Enable ACPI SDHCI host controller driver (PNP0D40).
#  - Depends: CONFIG_DRIVER_ACPI
CONFIG_DRIVER_ACPI_SDHCI          ?= n

# [Loopback Disk driver]
CONFIG_DRIVER_LOOP                ?= n

# [RAM Disk driver]
CONFIG_DRIVER_RAMDISK             ?= n

########################
# File Systems
########################

# [UFS]
CONFIG_DRIVER_FS_UFS              ?= n

# [FAT]
CONFIG_DRIVER_FS_FAT              ?= n

# [OverlayFS] 
# - OverlayFS mounts a read-onlye rootfs and a writable data images that exists on a boot FAT partition.
CONFIG_DRIVER_FS_OVERLAYFS        ?= n

# [Userfs]
#  - Description: Allow user programs to implement filesystems over /dev/userfs.
CONFIG_DRIVER_FS_USERFS           ?= n

########################
# Options
########################

# [Kernel Buffer Cache Size]
CONFIG_BUF_CACHE_KIB              ?= 0

# [Small Memory]
#  - Description: Size the kernel's static tables for a machine with a few MiB of memory.
CONFIG_KERN_SMALL_MEMORY          ?= n

################################################
# Network
################################################

########################
# Netowrk Stack
########################

# [Network Core]
CONFIG_KERN_NET                   ?= n

# [IPv4 Stack]
#  - Depends: CONFIG_KERN_NET
CONFIG_KERN_NET_IPV4              ?= n

# [IPv6 Stack]
#  - Depends on CONFIG_KERN_NET_IPV4
CONFIG_KERN_NET_IPV6              ?= n

# [Ethernet Stack]
#  - Depends: CONFIG_KERN_NET
CONFIG_KERN_NET_ETHERNET          ?= n

# [WiFi Stack]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
CONFIG_KERN_NET_WIFI              ?= n

########################
# Ethernet Drivers
########################

# [USB CDC driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_DRIVER_USB
CONFIG_DRIVER_USB_CDC             ?= n

# [USB CDC NCM Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_USB_CDC
CONFIG_DRIVER_USB_CDC_NCM         ?= n

# [USB CDC NCM Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_USB_CDC
CONFIG_DRIVER_USB_CDC_ECM         ?= n

# [Realtek RTL8125 PCIe Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_RTL8125         ?= n

# [Realtek RTL8111/8168 PCIe Gigabit Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_RTL8168         ?= n

# [Intel e1000 family (82574, I219) PCIe Gigabit Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_INTEL_GBE       ?= n

# [Realtek RTL8156/8157 USB Ethernet vendor mode driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_DRIVER_USB
CONFIG_DRIVER_USB_RTL815X         ?= n

# [RPi4 Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
CONFIG_DRIVER_RPI4_ETHERNET       ?= n

# [RPi5 Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
CONFIG_DRIVER_RPI5_ETHERNET       ?= n

# [Vision Five 2 Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
CONFIG_DRIVER_VF2_ETHERNET        ?= n

# [Moonphaser SoC v1 SD card slot driver]
CONFIG_DRIVER_MP1_SDIO            ?= n

# [Moonphaser SoC v1 Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
CONFIG_DRIVER_MP1_ETHERNET        ?= n

# [Moonphaser SoC v1 PCI Express root port driver]
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_MP1_PCIE            ?= n

# [PC/AT NE2000-compatible ISA Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
CONFIG_DRIVER_NE2000              ?= n

# [PC-98 LGY98 C-BUS Ethernet driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
CONFIG_DRIVER_LGY98               ?= n

########################
# WiFi Drivers
########################

# [Intel Wi-Fi PCIe driver (8265/9260/9560/AX200/AX201/AX210/AX211)]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_KERN_NET_WIFI
#  - CONFIG_DRIVER_PCI_INTEL_AX211 is the old name; when a configuration sets
#    it (y or n), it decides instead of CONFIG_DRIVER_PCI_INTEL_WIFI.
CONFIG_DRIVER_PCI_INTEL_WIFI      ?= n
CONFIG_DRIVER_PCI_INTEL_AX211     ?=

# [MediaTek MT792x PCIe Wi-Fi driver (MT7920/MT7921/MT7922/MT7925/MT7927)]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_KERN_NET_WIFI
CONFIG_DRIVER_PCI_MT792X          ?= n

# [Realtek RTL8822BU USB WiFi driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_KERN_NET_WIFI
#  - Depends: CONFIG_DRIVER_USB
CONFIG_DRIVER_USB_RTL8822BU       ?= n

# [RPi4 WiFi driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_KERN_NET_WIFI
CONFIG_DRIVER_RPI4_WIFI           ?= n

# [RPi5 WiFi driver]
#  - Depends: CONFIG_KERN_NET
#  - Depends: CONFIG_KERN_NET_ETHERNET
#  - Depends: CONFIG_KERN_NET_WIFI
CONFIG_DRIVER_RPI5_WIFI           ?= n

################################################
# Graphics
################################################

########################
# Framework
########################

# [GPU Core]
CONFIG_DRIVER_GPU                 ?= n

# [Legacy 2D Graphics Core]
CONFIG_DRIVER_GRAPHICS            ?= n

# [GPU Job Timeouts]
CONFIG_GPU_JOB_RESERVATION_MS     ?= 10000
CONFIG_GPU_JOB_EXECUTION_MS       ?= 60000
CONFIG_GPU_JOB_STOP_MS            ?= 10000
CONFIG_GPU_CONTROL_MS             ?= 10000

# [GPU Native Compute]
#  - Description: Take compute kernels already built for the GPU's
#    instruction set (VK_ZEDBSD_native_compute).  Only a driver that takes
#    them names the extension (i915 on graphics version 12); with y the
#    other drivers are as with n.
#  - Depends: CONFIG_DRIVER_GPU
CONFIG_GPU_NATIVE_COMPUTE         ?= n

########################
# GPU Drivers (/dev/gpuN)
########################

# [Intel i915 GPU Driver]
#  - Depends: CONFIG_DRIVER_GPU
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_I915            ?= n

# [Intel xe GPU Driver]
#  - Depends: CONFIG_DRIVER_GPU
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_XE              ?= n

# [NVIDIA RTX GPU Driver]
#  - Depends: CONFIG_DRIVER_GPU
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_NVRTX           ?= n

# [AMD RDNA GPU driver]
#  - Depends: CONFIG_DRIVER_GPU
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_AMDRDNA         ?= n

# [RPi4 VideoCore VI GPU driver]
#  - Depends: CONFIG_DRIVER_GPU
CONFIG_DRIVER_RPI4_GPU            ?= n

# [RPi5 VideoCore VII GPU driver]
#  - Depends: CONFIG_DRIVER_GPU
CONFIG_DRIVER_RPI5_GPU            ?= n

# [Vision Five 2 Imagination PowerVR GPU and WAVE511 Video Codex driver]
#  - Depends: CONFIG_DRIVER_GPU
CONFIG_DRIVER_VF2_GPU_VPU         ?= n

# [GHCI GPU driver]
#  - Depends: CONFIG_DRIVER_GPU
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_GHCI            ?= n

# [GHCI GPU driver on a device tree node]
#  - Depends: CONFIG_DRIVER_GPU
CONFIG_DRIVER_FDT_GHCI            ?= n

# [Venus GPU Driver]
#  - Depends: CONFIG_DRIVER_GPU
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_VENUS           ?= n

########################
# Legacy 2D Drivers
########################

# [Boot Linear Framebuffer driver]
#  - Depends: CONFIG_DRIVER_GRAPHICS
#  - Note: Enable only one of BOOTLFB, PCAT and PC98.
CONFIG_DRIVER_GRAPHICS_BOOTLFB    ?= n

# [PC/AT VGA driver]
#  - Depends: CONFIG_DRIVER_GRAPHICS
#  - Note: Enable only one of BOOTLFB, PCAT and PC98.
CONFIG_DRIVER_GRAPHICS_PCAT       ?= n

# [PC-98 GDC driver]
#  - Depends: CONFIG_DRIVER_GRAPHICS
#  - Note: Enable only one of BOOTLFB, PCAT and PC98.
CONFIG_DRIVER_GRAPHICS_PC98       ?= n

################################################
# Audio
################################################

########################
# Framework
########################

# [Audio Core]
CONFIG_DRIVER_AUDIO               ?= n

########################
# Drivers
########################

# [Intel HD Audio driver]
#  - Depends: CONFIG_DRIVER_AUDIO
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_HDA             ?= n

# [Intel ACE SoundWire audio driver]
#  - Depends: CONFIG_DRIVER_AUDIO
#  - Depends: CONFIG_DRIVER_PCI
#  - Depends: CONFIG_DRIVER_ACPI
CONFIG_DRIVER_PCI_ACE             ?= n

# [RPi4 PWM Audio driver]
#  - Depends: CONFIG_DRIVER_AUDIO
CONFIG_DRIVER_RPI4_AUDIO          ?= n

# [RPi5 HDMI Audio driver]
#  - Depends: CONFIG_DRIVER_AUDIO
CONFIG_DRIVER_RPI5_HDMI_AUDIO     ?= n

# [Vision Five 2 Audio driver]
#  - Depends: CONFIG_DRIVER_AUDIO
CONFIG_DRIVER_VF2_AUDIO           ?= n

################################################
# Input Device
################################################

########################
# Framework
########################

# [Generic HID driver]
CONFIG_DRIVER_HID                 ?= n

########################
# Drivers
########################

# None

################################################
# USB
################################################

########################
# Framework
########################

# [USB Core]
CONFIG_DRIVER_USB                 ?= n

########################
# Controller Drivers
########################

# [USB 1.1 OHCI driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_OHCI            ?= n

# [USB 1.1 UHCI driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_UHCI            ?= n

# [USB 2.0 EHCI driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_EHCI            ?= n

# [USB 3.0 XHCI driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_XHCI            ?= n

# [USB-C USCI driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_ACPI
CONFIG_DRIVER_TYPEC               ?= n

########################
# Class Drivers
########################

# [USB Hub driver]
#  - Depends: CONFIG_DRIVER_USB
CONFIG_DRIVER_USB_HUB             ?= n

# [USB Human Interface Device (HID) driver]
# - Depends: CONFIG_DRIVER_USB
CONFIG_DRIVER_USB_HID             ?= n

# [USB Mass Storage Device (MSD) driver]
#  - Depends: CONFIG_DRIVER_USB
CONFIG_DRIVER_USB_STORAGE         ?= n

# [USB Attached SCSI Protocol (UASP) driver]
#  - Depends: CONFIG_DRIVER_USB
CONFIG_DRIVER_USB_UASP            ?= n

# [USB Chip Card Interface Device (CCID) driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_SMARTCARD
CONFIG_DRIVER_USB_CCID            ?= n

# [USB Bluetooth driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_BT
CONFIG_DRIVER_USB_BT              ?= n

# [USB Video Class (UVC) driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_CAMERA
CONFIG_DRIVER_USB_UVC             ?= n

# [USB Audio Class (UAC) driver]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_AUDIO
CONFIG_DRIVER_USB_AUDIO           ?= n

# [USB serial adapters: the common part]
#  - Description: The terminals /dev/ttyU<N> of USB serial adapters.  Chosen by either adapter driver below.
#  - Depends: CONFIG_DRIVER_USB
CONFIG_DRIVER_USB_SERIAL          ?= n

# [USB serial adapter: Prolific PL2303]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_USB_SERIAL
CONFIG_DRIVER_USB_PL2303          ?= n

# [USB serial adapter: FTDI]
#  - Depends: CONFIG_DRIVER_USB
#  - Depends: CONFIG_DRIVER_USB_SERIAL
CONFIG_DRIVER_USB_FTDI            ?= n

################################################
# Bluetooth
################################################

########################
# Framework
########################

# [Generic Bluetooth HCI]
CONFIG_DRIVER_BT                  ?= n

# [Bluetooth Input Bridge] (/dev/input/bridge)
# - Depends: CONFIG_DRIVER_BT
# - Depends: CONFIG_DRIVER_HID
CONFIG_DRIVER_INPUT_BRIDGE        ?= n

########################
# Drivers
########################

# [RPi4 Bluetooth driver]
#  - Depends: CONFIG_DRIVER_BT
#  - Note: CONFIG_RPI4_SERIAL_CONSOLE=y keeps PL011 for the console and has no Bluetooth.
CONFIG_DRIVER_RPI4_BT             ?= n

# [RPi5 Onboard Bluetooth]
#  - CONFIG_DRIVER_BT
CONFIG_DRIVER_RPI5_BT             ?= n

################################################
# Thermal Management
################################################

########################
# Framework
########################

# [Kernel Thermal core]
CONFIG_KERN_THERMAL               ?= n

# [x86 Power Control driver] (/dev/thermal)
#  - Depends: CONFIG_KERN_THERMAL
CONFIG_DRIVER_X86_POWER_CONTROL   ?= n

# [RPi5 processor temperature and fan] (/dev/thermal)
#  - Depends: CONFIG_KERN_THERMAL
CONFIG_DRIVER_RPI5_FAN            ?= n

# [Dell Laptop Thermal] (/dev/thermal)
#  - Depends: CONFIG_KERN_THERMAL
CONFIG_DRIVER_DELL_SMM_BOOST      ?= n

################################################
# Scheduling
################################################

# [Desktop Thread Balancer]
#  - Description: Hint the scheduler which kind of core and which priority
#    each user thread should have, from what threads do and from the input
#    and GPU activity.  Core kinds come from the thermal core
#    (CONFIG_KERN_THERMAL; on x86 also CONFIG_DRIVER_X86_POWER_CONTROL);
#    without them only the priority hints work.
CONFIG_KERN_DESKTOP_BALANCER      ?= n

################################################
# Camera and Capture
################################################

########################
# Framework
########################

# [Camera Core (/dev/camN)]
CONFIG_DRIVER_CAMERA              ?= n

################################################
# Smart Card
################################################

########################
# Framework
########################

# [Smart Card Core]
CONFIG_DRIVER_SMARTCARD           ?= n

################################################
# Security Chip
################################################

########################
# Drivers
########################

# [TPM 2.0 driver] (/dev/security)
#  - Note: Not implemented yet, only the interfaces exist and no chip is looked for.
#  - Depends: CONFIG_DRIVER_ACPI
CONFIG_DRIVER_TPM                 ?= n

################################################
# ACPI
################################################

########################
# Framework
########################

# [ACPI Core]
CONFIG_DRIVER_ACPI                ?= n

################################################
# I2C/SPI/GPIO
################################################

########################
# Framework
########################

# [I2C Generic Driver]
CONFIG_DRIVER_I2C                 ?= n

# [GPIO Generic Driver]
#  - Note: Not implemented yet, only Intel GPIO exists.
CONFIG_DRIVER_GPIO                  ?= n

########################
# Drivers
########################

# [Intel LPSS I2C / AMD I2C driver] (Synopsis DesignWare I2C)
#  - Depends: CONFIG_DRIVER_I2C
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_LPSS_I2C        ?= n

# [Intel LPSS GPIO driver]
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_LPSS_GPIO       ?= n

# [AMD GPIO driver]
#  - Depends: CONFIG_DRIVER_PCI
#  - Note: Not implemented yet.
CONFIG_DRIVER_PCI_AMD_GPIO        ?= n

# [I2C-HID driver]
#  - Depends: CONFIG_DRIVER_I2C
#  - Depends: CONFIG_DRIVER_ACPI
#  - Optional: CONFIG_DRIVER_PCI_LPSS_GPIO
CONFIG_DRIVER_I2C_HID             ?= n

################################################
# Debug Options
################################################

# [PC/AT: Console to Serial Mirror]
CONFIG_PCAT_SERIAL_MIRROR         ?= n

# [RPi4: Serial Console] (PL011 on GPIO 14 and 15)
CONFIG_RPI4_SERIAL_CONSOLE        ?= n

# [RPi5: Serial Console] (PL011 on 3-pin debug connector)
CONFIG_RPI5_SERIAL_CONSOLE        ?= n

################################################
# Tests
################################################

include mk/test-config.mk

################################################
# Userland Programs
################################################

CONFIG_USERLAND_PROGRAMS          ?=

# [Userland Toolchain]
#  - Description: The compiler and binary tools that build libc, the
#    sysroot and the userland programs: llvm (the project's LLVM) or zcc
#    (zedBSD's own cc and tools, built by "make toolchain-zcc"; x86_64,
#    vf2, rpi4 and rpi5).  What zcc builds has its own directory,
#    build/<platform>-zcc.  The kernel's compiler is chosen apart, by
#    KERNEL_TOOLCHAIN (llvm by default, or zcc).
USERLAND_TOOLCHAIN                ?= llvm

# [Static Programs]
#  - Description: Link the programs statically: no run-time loader and
#    no shared C library at run time (a small machine without a cache).
CONFIG_USERLAND_STATIC            ?= n

# [Single Binary]
#  - Description: The packages whose programs are linked into one program
#    (crunch), each command's name a link to it, so that the commands
#    share one text in memory and one file on the disk.  The packages are
#    selected as well; a set-user-ID program stays a program of its own.
CONFIG_USERLAND_SINGLEBINARY      ?=

# [SSH Root Login]
#  - Description: Let root log in over SSH (PermitRootLogin of
#    /etc/ssh/sshd_config): y for yes, anything else for no.
CONFIG_SSHD_ROOT_LOGIN            ?= n

# [Image Packages]
#  - Description: The packages the image is made with (for example chromium):
#    taken from the package repository (IMAGE_PACKAGES_REPO), with the
#    packages they need, and installed into the root's tree by "make rootfs",
#    so that the root and the disk image hold them.  Empty: none.
CONFIG_IMAGE_PACKAGES             ?=

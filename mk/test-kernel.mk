# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Additional kernel test features and drivers for the kernel build.
#

# [PC/AT serial mirror of the console]
ifneq ($(filter y,$(CONFIG_PCAT_SERIAL_MIRROR)),)
KERN_CPPFLAGS += -DPCAT_SERIAL_MIRROR
endif

# [RPi4 / RPi5 serial console] (the PL011 / the debug UART carries the console)
ifneq ($(filter rpi4y rpi5y,$(PLATFORM)$(CONFIG_RPI4_SERIAL_CONSOLE) $(PLATFORM)$(CONFIG_RPI5_SERIAL_CONSOLE)),)
KERN_CPPFLAGS += -DARM64_SERIAL_CONSOLE
endif

# [Kernel Test] checkpoints
ifneq ($(filter y,$(CONFIG_KERNEL_TEST_CHECKPOINTS)),)
KERN_CPPFLAGS += -DKERN_TEST_CHECKPOINTS
endif

# [Kernel Test] input injection
ifneq ($(filter y,$(CONFIG_INPUT_TEST_INJECT)),)
KERN_CPPFLAGS += -DINPUT_TEST_INJECT
KERN_SOURCES += \
	src/drivers/generic/input-inject.c
endif

# [Kernel Test] security key loopback
ifneq ($(filter y,$(CONFIG_SECURITY_KEY_TEST_LOOPBACK)),)
KERN_CPPFLAGS += -DSECURITY_KEY_TEST_LOOPBACK
endif

# [Kernel Test] Bluetooth loopback
ifneq ($(filter y,$(CONFIG_BT_TEST_LOOPBACK)),)
KERN_CPPFLAGS += -DBT_TEST_LOOPBACK
endif

# [Kernel Test] USB HID checkpoint
ifneq ($(filter y,$(CONFIG_KERNEL_USB_HID_CHECKPOINT)),)
KERN_CPPFLAGS += -DCONFIG_KERNEL_USB_HID_CHECKPOINT=1
endif

# [Kernel Test] desktop thread balancer stress (needs the balancer)
ifeq ($(CONFIG_KERN_DESKTOP_BALANCER)$(CONFIG_KERN_DESKTOP_BALANCER_TEST),yy)
KERN_CPPFLAGS += -DCONFIG_KERN_DESKTOP_BALANCER_TEST=1
KERN_SOURCES += \
	src/kern/sched/sched-hint-test.c
endif

# [Kernel Test] TCP test loss (net.tcp.test_loss: TCP drops its own segments by a rule, to test loss recovery)
ifneq ($(filter y,$(CONFIG_TCP_TEST_LOSS)),)
KERN_CPPFLAGS += -DCONFIG_TCP_TEST_LOSS=1
endif

# [Kernel Test] Intel Wi-Fi test NMI (the driver forces a firmware NMI 30 s after the keys are active, at most 12 times per boot, to test recovery)
ifneq ($(filter y,$(CONFIG_INTEL_WIFI_TEST_NMI)),)
KERN_CPPFLAGS += -DCONFIG_INTEL_WIFI_TEST_NMI=1
endif

# [Kernel Test] MT792x test fatal (the driver raises a fatal error on request, to test recovery)
CONFIG_MT792X_TEST_FATAL ?= n
ifneq ($(filter y,$(CONFIG_MT792X_TEST_FATAL)),)
KERN_CPPFLAGS += -DCONFIG_MT792X_TEST_FATAL=1
endif

# [Kernel Test] thermal injection (/dev/thermal-inject)
ifneq ($(filter y,$(CONFIG_THERMAL_TEST_INJECT)),)
KERN_CPPFLAGS += -DCONFIG_THERMAL_TEST_INJECT=1
endif

# [Kernel Test] x86_64 local APIC in x2APIC mode
ifneq ($(filter y,$(CONFIG_X86_64_LAPIC_FORCE_X2APIC)),)
KERN_CPPFLAGS += -DCONFIG_X86_64_LAPIC_FORCE_X2APIC=1
endif

# [Kernel Test] amd64 NMI test hook (boot parameter amd64.nmi-test=SECONDS,ROUNDS; x86_64 only)
ifeq ($(PLATFORM)$(CONFIG_AMD64_NMI_TEST),x86_64y)
KERN_CPPFLAGS += -DAMD64_NMI_TEST=1
KERN_SOURCES += \
	src/hal/x86_64/bsp-pcat/nmi-test-policy.c \
	src/hal/x86_64/bsp-pcat/nmi-test.c
endif

# [Kernel Test] strict commit checks (a debug build of the commit books, the HAL window books and the physical claims)
ifneq ($(filter y,$(CONFIG_VM_COMMIT_VERIFY)),)
KERN_CPPFLAGS += -DCONFIG_VM_COMMIT_VERIFY=1
endif

# [Kernel Test] HAL window test (boot parameters vmwindowtest and vmwindowfail; x86_64 with PCI and the commit checks)
ifeq ($(ARCHITECTURE)$(CONFIG_DRIVER_PCI)$(CONFIG_VM_COMMIT_VERIFY)$(CONFIG_VM_WINDOW_TEST),x86_64yyy)
KERN_CPPFLAGS += -DCONFIG_VM_WINDOW_TEST=1
KERN_SOURCES += \
	src/drivers/pci/pci-vm-window-test.c
endif

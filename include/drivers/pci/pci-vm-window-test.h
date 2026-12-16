/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_DRIVERS_PCI_VM_WINDOW_TEST_H
#define KERN_DRIVERS_PCI_VM_WINDOW_TEST_H

/*
 * Starts the kernel thread that maps and unmaps a PCI BAR over and over.
 *
 * Only a test build has this.  The thread starts only when the boot command
 * line has the token vmwindowtest.
 */
void
drv_pci_vm_window_test_start(void);

#endif

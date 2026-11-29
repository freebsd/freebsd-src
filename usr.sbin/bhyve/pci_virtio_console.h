/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _PCI_VIRTIO_CONSOLE_H_
#define _PCI_VIRTIO_CONSOLE_H_

void pci_vtcon_set_cleanup_fd(int fd);
int pci_vtcon_monitor_collect(int fd);
void pci_vtcon_monitor_cleanup(void);

#endif

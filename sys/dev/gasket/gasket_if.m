#
# Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
#
# SPDX-License-Identifier: BSD-2-Clause
#

# Every method is called with the core's device lock held, from a context
# that is allowed to sleep.

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>

#include <dev/gasket/gasket.h>

INTERFACE gasket;

CODE {
	static int
	gasket_default_reset(device_t dev)
	{
		return (0);
	}

	static int
	gasket_default_open(device_t dev)
	{
		return (0);
	}

	static void
	gasket_default_close(device_t dev)
	{
	}

	static int
	gasket_default_ioctl(device_t dev, u_long cmd, caddr_t data, int fflag)
	{
		return (ENOTTY);
	}
};

#
# Called on first open and from GASKET_IOCTL_RESET.
#
METHOD int reset {
	device_t dev;
} DEFAULT gasket_default_reset;

#
# Hold the core in reset; register mappings outlive the descriptor.
# On failure no host pages are released.
#
METHOD int quiesce {
	device_t dev;
} DEFAULT gasket_default_reset;

#
# Power policy only, never relied on for DMA safety.
#
METHOD int enter_reset {
	device_t dev;
} DEFAULT gasket_default_reset;

#
# Session start, after reset.  An error fails the open.
#
METHOD int open {
	device_t dev;
} DEFAULT gasket_default_open;

#
# Session end: last descriptor and mapping gone, before quiesce.
#
METHOD void close {
	device_t dev;
} DEFAULT gasket_default_close;

#
# Chip ioctls from the owner, FWRITE only.  ENOTTY if unknown.
#
METHOD int ioctl {
	device_t dev;
	u_long cmd;
	caddr_t data;
	int fflag;
} DEFAULT gasket_default_ioctl;

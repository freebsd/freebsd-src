/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef	_ACPI_APPLE_GMUX_H_
#define	_ACPI_APPLE_GMUX_H_

enum acpi_apple_gpu {
	ACPI_APPLE_GPU_INTEGRATED,
	ACPI_APPLE_GPU_DISCRETE,
};

struct acpi_apple_gmux;

/*
 * Which GPU the GMUX routes the internal panel (and its DDC/AUX) to, and
 * switching it.  acquire returns ENXIO without a switchable GMUX; the
 * provider refuses detach until every reference is released.
 */
int	acpi_apple_gmux_acquire(struct acpi_apple_gmux **gmuxp);
void	acpi_apple_gmux_release(struct acpi_apple_gmux *gmux);
int	acpi_apple_gmux_display(struct acpi_apple_gmux *gmux,
	    enum acpi_apple_gpu *display, enum acpi_apple_gpu *ddc);
int	acpi_apple_gmux_switch(struct acpi_apple_gmux *gmux,
	    enum acpi_apple_gpu gpu);

#endif /* _ACPI_APPLE_GMUX_H_ */

#-
# Copyright (c) 2016 Landon Fuller <landon@landonf.org>
# All rights reserved.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions
# are met:
# 1. Redistributions of source code must retain the above copyright
#    notice, this list of conditions and the following disclaimer.
# 2. Redistributions in binary form must reproduce the above copyright
#    notice, this list of conditions and the following disclaimer in the
#    documentation and/or other materials provided with the distribution.
#
# THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
# IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
# OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
# IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT,
# INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
# (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
# SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
# CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
# OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE
# USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
#

#include <sys/types.h>
#include <sys/bus.h>

#include <dev/bhnd/bhnd.h>

INTERFACE bhnd_chipc;

#
# bhnd(4) ChipCommon interface.
#

HEADER {
	/* forward declarations */
	struct chipc_caps;
}

CODE {
	static struct chipc_caps *
	bhnd_chipc_null_get_caps(device_t dev)
	{
		panic("bhnd_chipc_generic_get_caps unimplemented");
	}
}


/**
 * Return the current value of the chipstatus register.
 *
 * @param dev A bhnd(4) ChipCommon device.
 *
 * Drivers should only use function for functionality that is not
 * available via another bhnd_chipc() function.
 *
 * @returns The chipstatus register value, or 0 if undefined by this
 * hardware (e.g. if @p dev is an EXTIF core).
 */
METHOD uint32_t read_chipst {
	device_t dev;
}

/**
 * Write @p value with @p mask directly to the chipctrl register.
 *
 * @param dev A bhnd(4) ChipCommon device.
 * @param value The value to write.
 * @param mask The mask of bits to be written from @p value.
 *
 * Drivers should only use function for functionality that is not
 * available via another bhnd_chipc() function.
 *
 * Currently, the only known valid use-case is in implementing a hardware
 * work-around for the BCM4321 PCIe rev7 core revision.
 */
METHOD void write_chipctrl {
	device_t dev;
	uint32_t value;
	uint32_t mask;
}

/**
 * Return a borrowed reference to ChipCommon's capability
 * table.
 *
 * @param dev A bhnd(4) ChipCommon device
 */
METHOD struct chipc_caps * get_caps {
	device_t dev;
} DEFAULT bhnd_chipc_null_get_caps;

/**
 * Enable hardware access to the SPROM/OTP source.
 * 
 * @param sc chipc driver state.
 *
 * @retval 0		success
 * @retval EBUSY	If enabling the hardware may conflict with
 *			other active devices.
 */
METHOD int enable_sprom {
	device_t dev;
}

/**
 * Release hardware access to the SPROM/OTP source.
 * 
 * @param sc chipc driver state.
 */
METHOD void disable_sprom {
	device_t dev;
}

/**
 * Bring up the SECI (serial ECI) link to a Bluetooth controller.
 *
 * @param dev A bhnd(4) ChipCommon device.
 * @param mode The SECI mode (0-7).
 *
 * @retval 0		success
 * @retval ENODEV	SECI is not supported by @p dev.
 * @retval EINVAL	@p mode is invalid.
 * @retval ETIMEDOUT	The SECI clock did not come up.
 */
METHOD int seci_init {
	device_t dev;
	u_int mode;
}

/**
 * Tell the SECI link which band the WLAN core moved to.
 *
 * @param dev A bhnd(4) ChipCommon device.
 * @param is_2g true for 2.4 GHz, false for 5 GHz.
 *
 * @retval 0		success
 * @retval ENODEV	SECI is not supported by @p dev.
 * @retval ETIMEDOUT	The SECI link did not accept the update.
 */
METHOD int seci_update_band {
	device_t dev;
	bool is_2g;
}

/**
 * Notify the Bluetooth side of the WLAN 2.4 GHz channel.
 *
 * @param dev A bhnd(4) ChipCommon device.
 * @param chan The 2.4 GHz channel, or 0 if WLAN is not on 2.4 GHz.
 * @param ht40 true if the channel is 40 MHz wide.
 *
 * @retval 0		success
 * @retval ENODEV	SECI is not supported by @p dev.
 */
METHOD int seci_notify_chan {
	device_t dev;
	u_int chan;
	bool ht40;
}

/**
 * Take the SECI link down.
 *
 * @param dev A bhnd(4) ChipCommon device.
 *
 * @retval 0		success
 * @retval ENODEV	SECI is not supported by @p dev.
 * @retval ETIMEDOUT	The SECI link did not drain.
 */
METHOD int seci_down {
	device_t dev;
}

/**
 * Return the SECI configuration register, or 0 if SECI is not supported.
 *
 * @param dev A bhnd(4) ChipCommon device.
 */
METHOD uint32_t read_seci_cfg {
	device_t dev;
}

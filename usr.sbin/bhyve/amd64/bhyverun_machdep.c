/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2011 NetApp, Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY NETAPP, INC ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL NETAPP, INC OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <sys/param.h>

#include <assert.h>
#include <err.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sysexits.h>

#include <vmmapi.h>

#include "acpi.h"
#include "atkbdc.h"
#include "bhyverun.h"
#ifdef BHYVE_SNAPSHOT
#include "snapshot.h"
#endif
#include "bootrom.h"
#include "config.h"
#include "config_schema.h"
#include "debug.h"
#include "e820.h"
#include "fwctl.h"
#include "ioapic.h"
#include "ipc.h"
#include "inout.h"
#include "kernemu_dev.h"
#include "mptbl.h"
#include "pci_emul.h"
#include "pci_irq.h"
#include "pci_lpc.h"
#include "rtc.h"
#include "smbiostbl.h"
#include "xmsr.h"

static const struct config_option config_options_machdep[] = {
	{ "bootvars", CONFIG_OPTION_STRING },
	{ "acpi_tables", CONFIG_OPTION_BOOL },
	{ "acpi_tables_in_memory", CONFIG_OPTION_BOOL },

	{ "gdb.address", CONFIG_OPTION_STRING },
	{ "gdb.port", CONFIG_OPTION_INTEGER },
	{ "gdb.wait", CONFIG_OPTION_BOOL },
	{ "keyboard.layout", CONFIG_OPTION_STRING },
	{ "rtc.use_localtime", CONFIG_OPTION_BOOL },

	{ "bios.vendor", CONFIG_OPTION_STRING },
	{ "bios.version", CONFIG_OPTION_STRING },
	{ "bios.release_date", CONFIG_OPTION_STRING },
	{ "system.family_name", CONFIG_OPTION_STRING },
	{ "system.manufacturer", CONFIG_OPTION_STRING },
	{ "system.product_name", CONFIG_OPTION_STRING },
	{ "system.serial_number", CONFIG_OPTION_STRING },
	{ "system.sku", CONFIG_OPTION_STRING },
	{ "system.version", CONFIG_OPTION_STRING },
	{ "board.manufacturer", CONFIG_OPTION_STRING },
	{ "board.product_name", CONFIG_OPTION_STRING },
	{ "board.version", CONFIG_OPTION_STRING },
	{ "board.serial_number", CONFIG_OPTION_STRING },
	{ "board.asset_tag", CONFIG_OPTION_STRING },
	{ "board.location", CONFIG_OPTION_STRING },
	{ "chassis.manufacturer", CONFIG_OPTION_STRING },
	{ "chassis.version", CONFIG_OPTION_STRING },
	{ "chassis.serial_number", CONFIG_OPTION_STRING },
	{ "chassis.asset_tag", CONFIG_OPTION_STRING },
	{ "chassis.sku", CONFIG_OPTION_STRING },
	{ "oemstring.N", CONFIG_OPTION_STRING },

	{ "x86.mptable", CONFIG_OPTION_BOOL },
	{ "x86.x2apic", CONFIG_OPTION_BOOL },
	{ "x86.strictio", CONFIG_OPTION_BOOL },
	{ "x86.strictmsr", CONFIG_OPTION_BOOL },
	{ "x86.verbosemsr", CONFIG_OPTION_BOOL },
	{ "x86.vmexit_on_hlt", CONFIG_OPTION_BOOL },
	{ "x86.vmexit_on_pause", CONFIG_OPTION_BOOL },

	{ "pci.B.S.F.wait", CONFIG_OPTION_BOOL },
	{ "pci.B.S.F.rfb", CONFIG_OPTION_STRING },
	{ "pci.B.S.F.vga", CONFIG_OPTION_STRING },
	{ "pci.B.S.F.w", CONFIG_OPTION_INTEGER },
	{ "pci.B.S.F.h", CONFIG_OPTION_INTEGER },
	{ "pci.B.S.F.password", CONFIG_OPTION_STRING },
	{ "pci.B.S.F.tcp", CONFIG_OPTION_STRING },

	{ "lpc.com1.path", CONFIG_OPTION_STRING },
	{ "lpc.com1.tcp", CONFIG_OPTION_STRING },
	{ "lpc.com2.path", CONFIG_OPTION_STRING },
	{ "lpc.com2.tcp", CONFIG_OPTION_STRING },
	{ "lpc.com3.path", CONFIG_OPTION_STRING },
	{ "lpc.com3.tcp", CONFIG_OPTION_STRING },
	{ "lpc.com4.path", CONFIG_OPTION_STRING },
	{ "lpc.com4.tcp", CONFIG_OPTION_STRING },
	{ "lpc.fwcfg", CONFIG_OPTION_STRING },
	{ "lpc.pc-testdev", CONFIG_OPTION_BOOL },
	{ "lpc.pcireg.*", CONFIG_OPTION_INTEGER },
	{ "lpc.pcireg.vendor", CONFIG_OPTION_INTEGER },
	{ "lpc.pcireg.device", CONFIG_OPTION_INTEGER },
	{ "lpc.pcireg.revid", CONFIG_OPTION_INTEGER },
	{ "lpc.pcireg.subvendor", CONFIG_OPTION_INTEGER },
	{ "lpc.pcireg.subdevice", CONFIG_OPTION_INTEGER },

	{ "tpm.path", CONFIG_OPTION_STRING },
	{ "tpm.ctrl_path", CONFIG_OPTION_STRING },
	{ "tpm.type", CONFIG_OPTION_STRING },
	{ "tpm.version", CONFIG_OPTION_STRING },
	{ "tpm.intf", CONFIG_OPTION_STRING },
	{ "tpm.ppi", CONFIG_OPTION_STRING },

	{ "pci.B.S.F.bus", CONFIG_OPTION_INTEGER },
	{ "pci.B.S.F.slot", CONFIG_OPTION_INTEGER },
	{ "pci.B.S.F.func", CONFIG_OPTION_INTEGER },
	{ "pci.B.S.F.pptdev", CONFIG_OPTION_STRING },
	{ "pci.B.S.F.rom", CONFIG_OPTION_STRING },
};

void
config_schema_merge_options_machdep(struct config_schema *schema)
{

	config_schema_merge_options(schema, NULL, config_options_machdep,
	    nitems(config_options_machdep));
}

void
bhyve_init_config(void)
{
	init_config();

	/* Set default values prior to option parsing. */
	set_config_bool("acpi_tables", true);
	set_config_bool("acpi_tables_in_memory", true);
	set_config_value("memory.size", "256M");
	set_config_bool("x86.strictmsr", true);
	set_config_bool("x86.verbosemsr", false);
	set_config_bool("x86.gvtd_disable", false);
	set_config_value("lpc.fwcfg", "bhyve");
	set_config_value("rundir", BHYVE_RUN_DIR);
}

void
bhyve_usage(int code)
{
	const char *progname;

	progname = getprogname();

	fprintf(stderr,
	    "Usage: %s [-aCDeHhPSuWwxY]\n"
	    "       %*s [-c [[cpus=]numcpus][,sockets=n][,cores=n][,threads=n]]\n"
	    "       %*s [-G port] [-k config_file] [-l lpc] [-m mem] [-o var=value]\n"
	    "       %*s [-p vcpuN[-vcpuM]]:hostcpuX[-hostcpuY]\n"
	    "       %*s [-r file] [-s pci] [-U uuid] vmname\n"
	    "       -a: local apic is in xAPIC mode (deprecated)\n"
	    "       -C: include guest memory in core file\n"
	    "       -c: number of CPUs and/or topology specification\n"
	    "       -D: destroy on power-off\n"
	    "       -e: exit on unhandled I/O access\n"
	    "       -G: start a debug server\n"
	    "       -H: vmexit from the guest on HLT\n"
	    "       -h: help\n"
	    "       -k: key=value flat config file\n"
	    "       -K: PS2 keyboard layout\n"
	    "       -l: LPC device configuration\n"
	    "       -M: monitor mode\n"
	    "       -m: memory size\n"
	    "       -N: don't reboot while in monitor mode\n"
	    "       -n: NUMA domain specification\n"
	    "       -o: set config 'var' to 'value'\n"
	    "       -P: vmexit from the guest on pause\n"
	    "       -p: pin 'vcpu' to 'hostcpu'\n"
#ifdef BHYVE_SNAPSHOT
	    "       -r: path to checkpoint file\n"
#endif
	    "       -S: guest memory cannot be swapped\n"
	    "       -s: <slot,driver,configinfo> PCI slot config\n"
	    "       -U: UUID\n"
	    "       -u: RTC keeps UTC time\n"
	    "       -W: force virtio to use single-vector MSI\n"
	    "       -w: ignore unimplemented MSRs\n"
	    "       -x: local APIC is in x2APIC mode\n"
	    "       -Y: disable MPtable generation\n",
	    progname, (int)strlen(progname), "", (int)strlen(progname), "",
	    (int)strlen(progname), "", (int)strlen(progname), "");
	exit(code);
}

void
bhyve_optparse(int argc, char **argv)
{
	const char *optstr;
	int c;

#ifdef BHYVE_SNAPSHOT
	optstr = "aehuwxACDHIMNPSWYk:f:o:p:G:c:s:m:n:l:K:U:r:";
#else
	optstr = "aehuwxACDHIMNPSWYk:f:o:p:G:c:s:m:n:l:K:U:";
#endif
	while ((c = getopt(argc, argv, optstr)) != -1) {
		switch (c) {
		case 'a':
			set_config_bool("x86.x2apic", false);
			break;
		case 'A':
			/*
			 * NOP. For backward compatibility. Most systems don't
			 * work properly without sane ACPI tables. Therefore,
			 * we're always generating them.
			 */
			break;
		case 'D':
			set_config_bool("destroy_on_poweroff", true);
			break;
		case 'p':
			if (bhyve_pincpu_parse(optarg) != 0) {
				errx(EX_USAGE, "invalid vcpu pinning "
				    "configuration '%s'", optarg);
			}
			break;
		case 'c':
			if (bhyve_topology_parse(optarg) != 0) {
			    errx(EX_USAGE, "invalid cpu topology "
				"'%s'", optarg);
			}
			break;
		case 'C':
			set_config_bool("memory.guest_in_core", true);
			break;
		case 'f':
			if (qemu_fwcfg_parse_cmdline_arg(optarg) != 0) {
				errx(EX_USAGE, "invalid fwcfg item '%s'",
				    optarg);
			}
			break;
		case 'G':
			bhyve_parse_gdb_options(optarg);
			break;
		case 'k':
			bhyve_parse_simple_config_file(optarg);
			break;
		case 'K':
			set_config_value("keyboard.layout", optarg);
			break;
		case 'l':
			if (strncmp(optarg, "help", strlen(optarg)) == 0) {
				lpc_print_supported_devices();
				exit(0);
			} else if (lpc_device_parse(optarg) != 0) {
				errx(EX_USAGE, "invalid lpc device "
				    "configuration '%s'", optarg);
			}
			break;
#ifdef BHYVE_SNAPSHOT
		case 'r':
			restore_file = optarg;
			break;
#endif
		case 's':
			if (strncmp(optarg, "help", strlen(optarg)) == 0) {
				pci_print_supported_devices();
				exit(0);
			} else if (pci_parse_slot(optarg) != 0)
				exit(BHYVE_EXIT_ERROR);
			else
				break;
		case 'S':
			set_config_bool("memory.wired", true);
			break;
		case 'm':
			set_config_value("memory.size", optarg);
			break;
		case 'M':
			set_config_bool("monitor.enabled", true);
			break;
		case 'n':
			if (bhyve_numa_parse(optarg) != 0)
				errx(EX_USAGE,
				    "invalid NUMA configuration "
				    "'%s'",
				    optarg);
			if (!get_config_bool("acpi_tables"))
				errx(EX_USAGE, "NUMA emulation requires ACPI");
			break;
		case 'N':
			set_config_bool("monitor.no_reboot", true);
			break;
		case 'o':
			if (strcmp(optarg, "help") == 0) {
				print_config_options();
				exit(0);
			}
			if (!bhyve_parse_config_option(optarg)) {
				errx(EX_USAGE,
				    "invalid configuration option '%s'",
				    optarg);
			}
			break;
		case 'H':
			set_config_bool("x86.vmexit_on_hlt", true);
			break;
		case 'I':
			/*
			 * The "-I" option was used to add an ioapic to the
			 * virtual machine.
			 *
			 * An ioapic is now provided unconditionally for each
			 * virtual machine and this option is now deprecated.
			 */
			break;
		case 'P':
			set_config_bool("x86.vmexit_on_pause", true);
			break;
		case 'e':
			set_config_bool("x86.strictio", true);
			break;
		case 'u':
			set_config_bool("rtc.use_localtime", false);
			break;
		case 'U':
			set_config_value("uuid", optarg);
			break;
		case 'w':
			set_config_bool("x86.strictmsr", false);
			break;
		case 'W':
			set_config_bool("virtio.msix", false);
			break;
		case 'x':
			set_config_bool("x86.x2apic", true);
			break;
		case 'Y':
			set_config_bool("x86.mptable", false);
			break;
		case 'h':
			bhyve_usage(0);
		default:
			bhyve_usage(1);
		}
	}

	/* Handle backwards compatibility aliases in config options. */
	bhyve_cfg_warn("lpc.bootrom", "bootrom");
	bhyve_cfg_warn("lpc.bootvars", "bootvars");
	bhyve_cfg_warn("virtio_msix", "virtio.msix");
	bhyve_cfg_warn("monitor", "monitor.enabled");
}

void
bhyve_init_vcpu(struct vcpu *vcpu)
{
	int err, tmp;

	if (get_config_bool_default("x86.vmexit_on_hlt", false)) {
		err = vm_get_capability(vcpu, VM_CAP_HALT_EXIT, &tmp);
		if (err < 0) {
			EPRINTLN("VM exit on HLT not supported");
			exit(BHYVE_EXIT_ERROR);
		}
		vm_set_capability(vcpu, VM_CAP_HALT_EXIT, 1);
	}

	if (get_config_bool_default("x86.vmexit_on_pause", false)) {
		/*
		 * pause exit support required for this mode
		 */
		err = vm_get_capability(vcpu, VM_CAP_PAUSE_EXIT, &tmp);
		if (err < 0) {
			EPRINTLN("SMP mux requested, no pause support");
			exit(BHYVE_EXIT_ERROR);
		}
		vm_set_capability(vcpu, VM_CAP_PAUSE_EXIT, 1);
	}

	if (get_config_bool_default("x86.x2apic", false))
		err = vm_set_x2apic_state(vcpu, X2APIC_ENABLED);
	else
		err = vm_set_x2apic_state(vcpu, X2APIC_DISABLED);

	if (err) {
		EPRINTLN("Unable to set x2apic state (%d)", err);
		exit(BHYVE_EXIT_ERROR);
	}

	vm_set_capability(vcpu, VM_CAP_ENABLE_INVPCID, 1);

	err = vm_set_capability(vcpu, VM_CAP_IPI_EXIT, 1);
	assert(err == 0);
}

void
bhyve_start_vcpu(struct vcpu *vcpu, bool bsp)
{
	int error;

	if (bsp) {
		if (bootrom_boot()) {
			error = vm_set_capability(vcpu,
			    VM_CAP_UNRESTRICTED_GUEST, 1);
			if (error != 0) {
				err(4, "ROM boot failed: unrestricted guest "
				    "capability not available");
			}
			error = vcpu_reset(vcpu);
			assert(error == 0);
		}
	} else {
		bhyve_init_vcpu(vcpu);

		/*
		 * Enable the 'unrestricted guest' mode for APs.
		 *
		 * APs startup in power-on 16-bit mode.
		 */
		error = vm_set_capability(vcpu, VM_CAP_UNRESTRICTED_GUEST, 1);
		assert(error == 0);
	}

	fbsdrun_addcpu(vcpu_id(vcpu));
}

int
bhyve_init_platform(struct vmctx *ctx, struct vcpu *bsp __unused)
{
	int error;

	error = init_msr();
	if (error != 0)
		return (error);
	init_inout();
	kernemu_dev_init();
	atkbdc_init(ctx);
	pci_irq_init(ctx);
	ioapic_init(ctx);
	rtc_init(ctx);
	sci_init(ctx);
	error = e820_init(ctx);
	if (error != 0)
		return (error);
	error = bootrom_loadrom(ctx);
	if (error != 0)
		return (error);

	return (0);
}

int
bhyve_init_platform_late(struct vmctx *ctx, struct vcpu *bsp __unused)
{
	int error;

	if (get_config_bool_default("x86.mptable", true)) {
		error = mptable_build(ctx, guest_ncpus);
		if (error != 0)
			return (error);
	}
	error = smbios_build(ctx);
	if (error != 0)
		return (error);
	error = e820_finalize();
	if (error != 0)
		return (error);

	if (bootrom_boot() && strcmp(lpc_fwcfg(), "bhyve") == 0)
		fwctl_init();

	if (get_config_bool("acpi_tables")) {
		error = acpi_build(ctx, guest_ncpus);
		assert(error == 0);
	}

	return (0);
}

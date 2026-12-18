/*-
 * Copyright (c) 2008-2010 Rui Paulo
 * Copyright (c) 2006 Marcel Moolenaar
 * All rights reserved.
 *
 * Copyright (c) 2016-2019 Netflix, Inc. written by M. Warner Losh
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <stand.h>

#include <sys/disk.h>
#include <sys/param.h>
#include <sys/reboot.h>
#include <sys/boot.h>
#ifdef EFI_ZFS_BOOT
#include <sys/zfs_bootenv.h>
#endif
#include <paths.h>
#include <netinet/in.h>
#include <netinet/in_systm.h>
#include <stdint.h>
#include <string.h>
#include <setjmp.h>
#include <disk.h>
#include <dev_net.h>
#include <net.h>
#include <machine/_inttypes.h>

#include <efi.h>
#include <efilib.h>
#include <efichar.h>

#include <Guid/DebugImageInfoTable.h>
#include <Guid/DxeServices.h>
#include <Guid/GlobalVariable.h>
#include <Guid/Mps.h>
#include <Guid/SmBios.h>
#include <Protocol/Rng.h>
#include <Protocol/SimpleNetwork.h>
#include <Protocol/SimpleTextIn.h>

#include <uuid.h>

#include <bootstrap.h>
#include <smbios.h>

#include <dev/random/fortuna.h>
#include <geom/eli/pkcs5v2.h>

#include "efizfs.h"
#include "framebuffer.h"

#include "platform/acfreebsd.h"
#include "acconfig.h"
#define ACPI_SYSTEM_XFACE

#if defined(__amd64__) && LACPI
#include <init_acpi.h>
#include <lacpi.h>
#else
#include <acpi.h>
#endif
#include "actypes.h"
#include "actbl.h"
#include <acpi_detect.h>

#include <acpi_detect.h>

#include "loader_efi.h"

struct arch_switch archsw = {	/* MI/MD interface boundary */
	.arch_autoload = efi_autoload,
	.arch_getdev = efi_getdev,
	.arch_copyin = efi_copyin,
	.arch_copyout = efi_copyout,
	.arch_file_measure = efi_tpm_measure_file,
#if defined(__amd64__) || defined(__i386__)
	.arch_hypervisor = x86_hypervisor,
#endif
	.arch_readin = efi_readin,
	.arch_zfs_probe = efi_zfs_probe,
};

// XXX These are from ???? Maybe ACPI which needs to define them?
// XXX EDK2 doesn't (or didn't as of Feb 2025)
#define HOB_LIST_TABLE_GUID \
    { 0x7739f24c, 0x93d7, 0x11d4, {0x9a, 0x3a, 0x0, 0x90, 0x27, 0x3f, 0xc1, 0x4d} }
#define LZMA_DECOMPRESSION_GUID \
	{ 0xee4e5898, 0x3914, 0x4259, {0x9d, 0x6e, 0xdc, 0x7b, 0xd7, 0x94, 0x3, 0xcf} }
#define ARM_MP_CORE_INFO_TABLE_GUID \
	{ 0xa4ee0728, 0xe5d7, 0x4ac5, {0xb2, 0x1e, 0x65, 0x8e, 0xd8, 0x57, 0xe8, 0x34} }
#define ESRT_TABLE_GUID \
	{ 0xb122a263, 0x3661, 0x4f68, {0x99, 0x29, 0x78, 0xf8, 0xb0, 0xd6, 0x21, 0x80} }
#define MEMORY_TYPE_INFORMATION_TABLE_GUID \
    { 0x4c19049f, 0x4137, 0x4dd3, {0x9c, 0x10, 0x8b, 0x97, 0xa8, 0x3f, 0xfd, 0xfa} }
#define FDT_TABLE_GUID \
    { 0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0} }

EFI_GUID devid = DEVICE_PATH_PROTOCOL;
EFI_GUID globalvar = EFI_GLOBAL_VARIABLE;
EFI_GUID imgid = LOADED_IMAGE_PROTOCOL;
EFI_GUID mps = MPS_TABLE_GUID;
EFI_GUID netid = EFI_SIMPLE_NETWORK_PROTOCOL_GUID;
EFI_GUID smbios = SMBIOS_TABLE_GUID;
EFI_GUID smbios3 = SMBIOS3_TABLE_GUID;
EFI_GUID dxe = DXE_SERVICES_TABLE_GUID;
EFI_GUID hoblist = HOB_LIST_TABLE_GUID;
EFI_GUID lzmadecomp = LZMA_DECOMPRESSION_GUID;
EFI_GUID mpcore = ARM_MP_CORE_INFO_TABLE_GUID;
EFI_GUID esrt = ESRT_TABLE_GUID;
EFI_GUID memtype = MEMORY_TYPE_INFORMATION_TABLE_GUID;
EFI_GUID debugimg = EFI_DEBUG_IMAGE_INFO_TABLE_GUID;
EFI_GUID fdtdtb = FDT_TABLE_GUID;
EFI_GUID inputid = EFI_SIMPLE_TEXT_INPUT_PROTOCOL_GUID;
EFI_GUID rng_guid = EFI_RNG_PROTOCOL_GUID;

/*
 * Number of seconds to wait for a keystroke before exiting with failure
 * in the event no currdev is found. -2 means always break, -1 means
 * never break, 0 means poll once and then reboot, > 0 means wait for
 * that many seconds. "fail_timeout" can be set in the environment as
 * well.
 */
static int fail_timeout = 5;

/*
 * Current boot variable
 */
UINT16 boot_current;

/*
 * Image that we booted from.
 */
EFI_LOADED_IMAGE *boot_img;

enum boot_policies {
	STRICT,
	RELAXED,
} boot_policy = STRICT;

const char *policy_map[] = {
	[STRICT] = "strict",
	[RELAXED] = "relaxed",
};

static bool
has_keyboard(void)
{
	EFI_STATUS status;
	EFI_DEVICE_PATH *path;
	EFI_HANDLE *hin, *hin_end, *walker;
	UINTN sz;
	bool retval = false;

	/*
	 * Find all the handles that support the SIMPLE_TEXT_INPUT_PROTOCOL and
	 * do the typical dance to get the right sized buffer.
	 */
	sz = 0;
	hin = NULL;
	status = BS->LocateHandle(ByProtocol, &inputid, 0, &sz, 0);
	if (status == EFI_BUFFER_TOO_SMALL) {
		hin = (EFI_HANDLE *)malloc(sz);
		status = BS->LocateHandle(ByProtocol, &inputid, 0, &sz,
		    hin);
		if (EFI_ERROR(status))
			free(hin);
	}
	if (EFI_ERROR(status))
		return retval;

	/*
	 * Look at each of the handles. If it supports the device path protocol,
	 * use it to get the device path for this handle. Then see if that
	 * device path matches either the USB device path for keyboards or the
	 * legacy device path for keyboards.
	 */
	hin_end = &hin[sz / sizeof(*hin)];
	for (walker = hin; walker < hin_end; walker++) {
		status = OpenProtocolByHandle(*walker, &devid, (void **)&path);
		if (EFI_ERROR(status))
			continue;

		while (!IsDevicePathEnd(path)) {
			/*
			 * Check for the ACPI keyboard node. All PNP3xx nodes
			 * are keyboards of different flavors. Note: It is
			 * unclear of there's always a keyboard node when
			 * there's a keyboard controller, or if there's only one
			 * when a keyboard is detected at boot.
			 */
			if (DevicePathType(path) == ACPI_DEVICE_PATH &&
			    (DevicePathSubType(path) == ACPI_DP ||
				DevicePathSubType(path) == ACPI_EXTENDED_DP)) {
				ACPI_HID_DEVICE_PATH  *acpi;

				acpi = (ACPI_HID_DEVICE_PATH *)(void *)path;
				if ((EISA_ID_TO_NUM(acpi->HID) & 0xff00) == 0x300 &&
				    (acpi->HID & 0xffff) == PNP_EISA_ID_CONST) {
					retval = true;
					goto out;
				}
			/*
			 * Check for USB keyboard node, if present. Unlike a
			 * PS/2 keyboard, these definitely only appear when
			 * connected to the system.
			 */
			} else if (DevicePathType(path) == MESSAGING_DEVICE_PATH &&
			    DevicePathSubType(path) == MSG_USB_CLASS_DP) {
				USB_CLASS_DEVICE_PATH *usb;

				usb = (USB_CLASS_DEVICE_PATH *)(void *)path;
				if (usb->DeviceClass == 3 && /* HID */
				    usb->DeviceSubClass == 1 && /* Boot devices */
				    usb->DeviceProtocol == 1) { /* Boot keyboards */
					retval = true;
					goto out;
				}
			}
			path = NextDevicePathNode(path);
		}
	}
out:
	free(hin);
	return retval;
}

static void
set_currdev_devdesc(struct devdesc *currdev)
{
	const char *devname;

	devname = devformat(currdev);
	printf("Setting currdev to %s\n", devname);
	set_currdev(devname);
}

static void
set_currdev_devsw(struct devsw *dev, int unit)
{
	struct disk_devdesc currdev;

	/*
	 * Always allocate the disk_devdesc superset: dv_fmtdev == disk_fmtdev
	 * means devformat() reads d_slice/d_partition (see disk_fmtdev()),
	 * which a plain struct devdesc doesn't have room for. A devsw that
	 * doesn't need them just ignores the extra, zeroed fields.
	 */
	memset(&currdev, 0, sizeof(currdev));
	currdev.dd.d_dev = dev;
	currdev.dd.d_unit = unit;
	if (dev->dv_fmtdev == disk_fmtdev) {
		currdev.d_slice = D_SLICENONE;
		currdev.d_partition = D_PARTNONE;
	}

	set_currdev_devdesc(&currdev.dd);
}

static void
set_currdev_pdinfo(pdinfo_t *dp)
{

	/*
	 * Disks are special: they have partitions. if the parent
	 * pointer is non-null, we're a partition not a full disk
	 * and we need to adjust currdev appropriately.
	 */
	if (dp->pd_devsw->dv_type == DEVT_DISK) {
		struct disk_devdesc currdev;

		currdev.dd.d_dev = dp->pd_devsw;
		if (dp->pd_parent == NULL) {
			currdev.dd.d_unit = dp->pd_unit;
			currdev.d_slice = D_SLICENONE;
			currdev.d_partition = D_PARTNONE;
		} else {
			currdev.dd.d_unit = dp->pd_parent->pd_unit;
			currdev.d_slice = dp->pd_unit;
			currdev.d_partition = D_PARTISGPT; /* XXX Assumes GPT */
		}
		set_currdev_devdesc((struct devdesc *)&currdev);
	} else {
		set_currdev_devsw(dp->pd_devsw, dp->pd_unit);
	}
}

static bool
sanity_check_currdev(void)
{
	struct stat st;

	return (stat(PATH_DEFAULTS_LOADER_CONF, &st) == 0 ||
#ifdef PATH_BOOTABLE_TOKEN
	    stat(PATH_BOOTABLE_TOKEN, &st) == 0 || /* non-standard layout */
#endif
	    stat(PATH_KERNEL, &st) == 0);
}

#ifdef EFI_ZFS_BOOT
static bool
probe_zfs_currdev(uint64_t guid)
{
	char buf[VDEV_PAD_SIZE];
	char *devname;
	struct zfs_devdesc currdev;

	currdev.dd.d_dev = &zfs_dev;
	currdev.dd.d_unit = 0;
	currdev.pool_guid = guid;
	currdev.root_guid = 0;
	devname = devformat(&currdev.dd);
	set_currdev(devname);
	printf("Setting currdev to %s\n", devname);
	init_zfs_boot_options(devname);

	if (zfs_get_bootonce(&currdev, OS_BOOTONCE, buf, sizeof(buf)) == 0) {
		printf("zfs bootonce: %s\n", buf);
		set_currdev(buf);
		setenv("zfs-bootonce", buf, 1);
	}
	(void)zfs_attach_nvstore(&currdev);

	return (sanity_check_currdev());
}
#endif

static bool
probe_md_currdev(void)
{
#ifdef LOADER_MD_SUPPORT
	struct disk_devdesc dev;
	uint64_t mediasize;
	bool rv;

	/*
	 * md is a DEVT_DISK, so it needs a disk_devdesc: set_currdev_devsw()
	 * would pass a plain devdesc and devformat() would read the slice and
	 * partition off the end of it. Leave both wild for md_open() to
	 * resolve against whatever partition table the image carries.
	 */
	dev.dd.d_dev = &md_dev;
	dev.dd.d_unit = 0;
	dev.dd.d_opendata = NULL;
	dev.d_slice = D_SLICEWILD;
	dev.d_partition = D_PARTWILD;
	dev.d_offset = 0;

	/*
	 * devformat() prints d_slice verbatim, and D_SLICEWILD is 0, which
	 * would name a slice that cannot exist. Open the device first so
	 * disk_open() writes the resolved slice and partition back, then
	 * name that.
	 */
	if (md_get_size(0, &mediasize) == 0 &&
	    disk_open(&dev, mediasize, MD_BLOCK_SIZE) == 0) {
		disk_close(&dev);
	} else {
		/* No partition table: use the whole image as the filesystem. */
		dev.d_slice = D_SLICENONE;
		dev.d_partition = D_PARTNONE;
	}

	set_currdev_devdesc((struct devdesc *)&dev);
	rv = sanity_check_currdev();
	if (!rv) {
		/*
		 * No directly-mountable filesystem at the start of the
		 * image (e.g. a partitioned memdisk= image, like a release
		 * memstick, rather than a bare UFS/ZFS ramdisk/initmd).  Try
		 * the best FreeBSD slice/partition instead of giving up.
		 */
		dev.d_slice = D_SLICEWILD;
		dev.d_partition = D_PARTWILD;
		set_currdev_devdesc(&dev.dd);
		rv = sanity_check_currdev();
	}
	if (!rv)
		printf("MD not present\n");
	return (rv);
#else
	return (false);
#endif
}

/*
 * Try the passed in partition or entire disk to see if we can find a bootable
 * partition or zpool.
 */
static bool
try_as_currdev(pdinfo_t *pp, bool verbose)
{
	if (verbose) {
		CHAR16 *text = efi_devpath_name(pp->pd_devpath);
		if (text != NULL) {
			printf("Trying: %S\n", text);
			efi_free_devpath_name(text);
		}
	}
#ifdef EFI_ZFS_BOOT
	uint64_t guid;

	/*
	 * If there's a zpool on this device, try it as a ZFS
	 * filesystem, which has somewhat different setup than all
	 * other types of fs due to imperfect loader integration.
	 * This all stems from ZFS being both a device (zpool) and
	 * a filesystem, plus the boot env feature.
	 */
	if (efizfs_get_guid_by_handle(pp->pd_handle, &guid))
		return (probe_zfs_currdev(guid));
#endif
	/*
	 * All other filesystems just need the pdinfo
	 * initialized in the standard way.
	 */
	set_currdev_pdinfo(pp);
	return (sanity_check_currdev());
}

/*
 * Given a disk, try each of its partitions as the boot device.
 */
static int
try_disk_and_partitions(pdinfo_t *disk, EFI_HANDLE skip_handle)
{
	pdinfo_t *pp;

	if (disk == NULL)
		return (ENOENT);

	if (try_as_currdev(disk, true))
		return (0);

	STAILQ_FOREACH(pp, &disk->pd_part, pd_link) {
		if (pp->pd_handle == skip_handle)
			continue;
		if (try_as_currdev(pp, true))
			return (0);
	}
	return (ENOENT);
}

/*
 * Search the boot device first (i.e. the device we were loaded from and any
 * sibling partitions).  Per the UEFI specification, filesystems on other
 * devices must not be preferred until the boot device has been fully
 * exhausted.
 */
static int
try_boot_device_partitions(void)
{
	pdinfo_t *dp;
	CHAR16 *text;

	dp = efiblk_get_pdinfo_by_handle(boot_img->DeviceHandle);
	if (dp == NULL)
		return (ENOENT);

	text = efi_devpath_name(dp->pd_devpath);
	if (text != NULL) {
		printf("Trying ESP device: %S\n", text);
		efi_free_devpath_name(text);
	}

	/*
	 * Usually this is the ESP, which holds no root filesystem, and the
	 * sibling walk below is what finds the root.  But when we have been
	 * chainloaded (gptboot.efi hands us the partition it selected with
	 * the GPT bootme attribute), this is the partition we are meant to
	 * boot from, so it must be tried before its siblings.
	 */
	if (try_as_currdev(dp, false))
		return (0);

	return (try_disk_and_partitions(dp->pd_parent, dp->pd_handle));
}

/*
 * Sometimes we get filenames that are all upper case
 * and/or have backslashes in them. Filter all this out
 * if it looks like we need to do so.
 */
static void
fix_dosisms(char *p)
{
	while (*p) {
		if (isupper(*p))
			*p = tolower(*p);
		else if (*p == '\\')
			*p = '/';
		p++;
	}
}

#define SIZE(dp, edp) (size_t)((intptr_t)(void *)edp - (intptr_t)(void *)dp)

enum { BOOT_INFO_OK = 0, BAD_CHOICE = 1, NOT_SPECIFIC = 2  };
static int
match_boot_info(char *boot_info, size_t bisz)
{
	uint32_t attr;
	uint16_t fplen;
	size_t len;
	char *walker, *ep;
	EFI_DEVICE_PATH *dp, *edp, *first_dp, *last_dp;
	pdinfo_t *pp;
	CHAR16 *descr;
	char *kernel = NULL;
	FILEPATH_DEVICE_PATH  *fp;
	struct stat st;
	CHAR16 *text;

	/*
	 * FreeBSD encodes its boot loading path into the boot loader
	 * BootXXXX variable. We look for the last one in the path
	 * and use that to load the kernel. However, if we only find
	 * one DEVICE_PATH, then there's nothing specific and we should
	 * fall back.
	 *
	 * In an ideal world, we'd look at the image handle we were
	 * passed, match up with the loader we are and then return the
	 * next one in the path. This would be most flexible and cover
	 * many chain booting scenarios where you need to use this
	 * boot loader to get to the next boot loader. However, that
	 * doesn't work. We rarely have the path to the image booted
	 * (just the device) so we can't count on that. So, we do the
	 * next best thing: we look through the device path(s) passed
	 * in the BootXXXX variable. If there's only one, we return
	 * NOT_SPECIFIC. Otherwise, we look at the last one and try to
	 * load that. If we can, we return BOOT_INFO_OK. Otherwise we
	 * return BAD_CHOICE for the caller to sort out.
	 */
	if (bisz < sizeof(attr) + sizeof(fplen) + sizeof(CHAR16))
		return NOT_SPECIFIC;
	walker = boot_info;
	ep = walker + bisz;
	memcpy(&attr, walker, sizeof(attr));
	walker += sizeof(attr);
	memcpy(&fplen, walker, sizeof(fplen));
	walker += sizeof(fplen);
	descr = (CHAR16 *)(intptr_t)walker;
	len = ucs2len(descr);
	walker += (len + 1) * sizeof(CHAR16);
	last_dp = first_dp = dp = (EFI_DEVICE_PATH *)walker;
	edp = (EFI_DEVICE_PATH *)(walker + fplen);
	if ((char *)edp > ep)
		return NOT_SPECIFIC;
	while (dp < edp && SIZE(dp, edp) > sizeof(EFI_DEVICE_PATH)) {
		text = efi_devpath_name(dp);
		if (text != NULL) {
			printf("   BootInfo Path: %S\n", text);
			efi_free_devpath_name(text);
		}
		last_dp = dp;
		dp = (EFI_DEVICE_PATH *)((char *)dp + efi_devpath_length(dp));
	}

	/*
	 * If there's only one item in the list, then nothing was
	 * specified. Or if the last path doesn't have a media
	 * path in it. Those show up as various VenHw() nodes
	 * which are basically opaque to us. Don't count those
	 * as something specifc.
	 */
	if (last_dp == first_dp) {
		printf("Ignoring Boot%04x: Only one DP found\n", boot_current);
		return NOT_SPECIFIC;
	}
	if (efi_devpath_to_media_path(last_dp) == NULL) {
		printf("Ignoring Boot%04x: No Media Path\n", boot_current);
		return NOT_SPECIFIC;
	}

	/*
	 * OK. At this point we either have a good path or a bad one.
	 * Let's check.
	 */
	pp = efiblk_get_pdinfo_by_device_path(last_dp);
	if (pp == NULL) {
		printf("Ignoring Boot%04x: Device Path not found\n", boot_current);
		return BAD_CHOICE;
	}
	set_currdev_pdinfo(pp);
	if (!sanity_check_currdev()) {
		printf("Ignoring Boot%04x: sanity check failed\n", boot_current);
		return BAD_CHOICE;
	}

	/*
	 * OK. We've found a device that matches, next we need to check the last
	 * component of the path. If it's a file, then we set the default kernel
	 * to that. Otherwise, just use this as the default root.
	 *
	 * Reminder: we're running very early, before we've parsed the defaults
	 * file, so we may need to have a hack override.
	 */
	dp = efi_devpath_last_node(last_dp);
	if (DevicePathType(dp) !=  MEDIA_DEVICE_PATH ||
	    DevicePathSubType(dp) != MEDIA_FILEPATH_DP) {
		printf("Using Boot%04x for root partition\n", boot_current);
		return (BOOT_INFO_OK);		/* use currdir, default kernel */
	}
	fp = (FILEPATH_DEVICE_PATH *)dp;
	ucs2_to_utf8(fp->PathName, &kernel);
	if (kernel == NULL) {
		printf("Not using Boot%04x: can't decode kernel\n", boot_current);
		return (BAD_CHOICE);
	}
	if (*kernel == '\\' || isupper(*kernel))
		fix_dosisms(kernel);
	if (stat(kernel, &st) != 0) {
		free(kernel);
		printf("Not using Boot%04x: can't find %s\n", boot_current,
		    kernel);
		return (BAD_CHOICE);
	}
	setenv("kernel", kernel, 1);
	free(kernel);
	text = efi_devpath_name(last_dp);
	if (text) {
		printf("Using Boot%04x %S + %s\n", boot_current, text,
		    kernel);
		efi_free_devpath_name(text);
	}

	return (BOOT_INFO_OK);
}

/*
 * Look at the passed-in boot_info, if any. If we find it then we need
 * to see if we can find ourselves in the boot chain. If we can, and
 * there's another specified thing to boot next, assume that the file
 * is loaded from / and use that for the root filesystem. If can't
 * find the specified thing, we must fail the boot. If we're last on
 * the list, then we fallback to looking for the first available /
 * candidate (ZFS, if there's a bootable zpool, otherwise a UFS
 * partition that has either /boot/defaults/loader.conf on it or
 * /boot/kernel/kernel (the default kernel) that we can use.
 *
 * We always fail if we can't find the right thing. However, as
 * a concession to buggy UEFI implementations, like u-boot, if
 * we have determined that the host is violating the UEFI boot
 * manager protocol, we'll signal the rest of the program that
 * a drop to the OK boot loader prompt is possible.
 */
static int
find_currdev(bool do_bootmgr, char *boot_info, size_t boot_info_sz)
{
	pdinfo_t *dp;
	EFI_DEVICE_PATH *devpath, *copy;
	EFI_HANDLE h;
	struct devsw *dev;
	int unit;
	uint64_t extra;
	int rv;
	char *rootdev;

	/*
	 * First choice: if rootdev is already set, use that, even if
	 * it's wrong.
	 */
	rootdev = getenv("rootdev");
	if (rootdev != NULL && *rootdev != '\0') {
		printf("    Setting currdev to configured rootdev %s\n",
		    rootdev);
		set_currdev(rootdev);
		return (0);
	}

	/*
	 * Second choice: If uefi_rootdev is set, translate that UEFI device
	 * path to the loader's internal name and use that.
	 */
	do {
		rootdev = getenv("uefi_rootdev");
		if (rootdev == NULL)
			break;
		devpath = efi_name_to_devpath(rootdev);
		if (devpath == NULL)
			break;
		dp = efiblk_get_pdinfo_by_device_path(devpath);
		efi_devpath_free(devpath);
		if (dp == NULL)
			break;
		printf("    Trying uefi_rootdev %s\n", rootdev);
		/* if just a partition, just try that */
		h = NULL;
		if (dp->pd_parent != NULL) {
			if (try_as_currdev(dp, false))
				return (0);
			/* That failed? Try the whole disk, but skip this part */
			h = dp->pd_handle;
			dp = dp->pd_parent;
		}
		/* otherwise, it's a full disk, so try all its partitions */
		if (try_disk_and_partitions(dp, h) == 0)
			return (0);
		break;
	} while (0);

	/*
	 * Third choice: If there is an MD device, try to use that.
	 */
	if (probe_md_currdev())
		return (0);

	/*
	 * Forth choice: If we can find out image boot_info, and there's
	 * a follow-on boot image in that boot_info, use that. In this
	 * case root will be the partition specified in that image and
	 * we'll load the kernel specified by the file path. Should there
	 * not be a filepath, we use the default. This filepath overrides
	 * loader.conf.
	 */
	if (do_bootmgr) {
		rv = match_boot_info(boot_info, boot_info_sz);
		switch (rv) {
		case BOOT_INFO_OK:	/* We found it */
			return (0);
		case BAD_CHOICE:	/* specified file not found -> error */
			/* XXX do we want to have an escape hatch for last in boot order? */
			return (ENOENT);
		} /* Nothing specified, try normal match */
	}

	/*
	 * Fifth choice: try all the partitions on the boot device.
	 */
	if (try_boot_device_partitions() == 0)
		return (0);

#ifdef EFI_ZFS_BOOT
	/*
	 * Sixth Choice: Probe the boot disk for ZFS and then probe the non-boot
	 * disk if we have a relaxed boot poluicy.
	 */
	{
		zfsinfo_list_t *zfsinfo = efizfs_get_zfsinfo_list();
		zfsinfo_t *zi;

		/*
		 * Try ZFS pool(s) on the boot device not reachable via
		 * the partition walk above.
		 */
		STAILQ_FOREACH(zi, zfsinfo, zi_link) {
			if (zi->zi_handle != boot_img->DeviceHandle)
				continue;
			printf("Trying ZFS pool 0x%jx\n", zi->zi_pool_guid);
			if (probe_zfs_currdev(zi->zi_pool_guid))
				return (0);
		}

		/*
		 * With a relaxed policy, try pools on other devices only
		 * after the boot device has no bootable root.
		 */
		if (boot_policy == RELAXED) {
			STAILQ_FOREACH(zi, zfsinfo, zi_link) {
				if (zi->zi_handle == boot_img->DeviceHandle)
					continue;
				printf("Trying ZFS pool 0x%jx\n",
				    zi->zi_pool_guid);
				if (probe_zfs_currdev(zi->zi_pool_guid))
					return (0);
			}
		}
	}
#endif /* EFI_ZFS_BOOT */

	/*
	 * Seventh choice: Try the device handle from our loaded image first.
	 * If that fails, use the device path from the loaded image and see if
	 * any of the nodes in that path match one of the enumerated
	 * handles. Currently, this handle list is only for netboot.
	 */
	if (efi_handle_lookup(boot_img->DeviceHandle, &dev, &unit, &extra) == 0) {
		set_currdev_devsw(dev, unit);
		if (sanity_check_currdev())
			return (0);
	}

	/*
	 * Eighth choice: look up the device handle... This loops through the
	 * entries to find the device handle. The network protocols have long
	 * strings of device nodes in the device path, and this may make
	 * something work.
	 */
	copy = NULL;
	devpath = efi_lookup_image_devpath(IH);
	while (devpath != NULL) {
		h = efi_devpath_handle(devpath);
		if (h == NULL)
			break;

		free(copy);
		copy = NULL;

		if (efi_handle_lookup(h, &dev, &unit, &extra) == 0) {
			set_currdev_devsw(dev, unit);
			if (sanity_check_currdev())
				return (0);
		}

		devpath = efi_lookup_devpath(h);
		if (devpath != NULL) {
			copy = efi_devpath_trim(devpath);
			devpath = copy;
		}
	}
	free(copy);

	return (ENOENT);
}

static bool
interactive_interrupt(const char *msg)
{
	time_t now, then, last;

	last = 0;
	now = then = getsecs();
	printf("%s\n", msg);
	if (fail_timeout == -2)		/* Always break to OK */
		return (true);
	if (fail_timeout == -1)		/* Never break to OK */
		return (false);
	do {
		if (last != now) {
			printf("press any key to interrupt reboot in %d seconds\r",
			    fail_timeout - (int)(now - then));
			last = now;
		}

		/* XXX no pause or timeout wait for char */
		if (ischar()) {
			(void)getchar();
			return (true);
		}
		now = getsecs();
	} while (now - then < fail_timeout);
	return (false);
}

static int
parse_args(int argc, CHAR16 *argv[])
{
	int i, howto;
	char var[128];

	/*
	 * Parse the args to set the console settings, etc
	 * boot1.efi passes these in, if it can read /boot.config or /boot/config
	 * or iPXE may be setup to pass these in. Or the optional argument in the
	 * boot environment was used to pass these arguments in (in which case
	 * neither /boot.config nor /boot/config are consulted).
	 *
	 * Loop through the args, and for each one that contains an '=' that is
	 * not the first character, add it to the environment.  This allows
	 * loader and kernel env vars to be passed on the command line.  Convert
	 * args from UCS-2 to ASCII (16 to 8 bit) as they are copied (though this
	 * method is flawed for non-ASCII characters).
	 */
	howto = 0;
	for (i = 0; i < argc; i++) {
		cpy16to8(argv[i], var, sizeof(var));
		howto |= boot_parse_arg(var);
	}

	return (howto);
}

static void
setenv_int(const char *key, int val)
{
	char buf[20];

	snprintf(buf, sizeof(buf), "%d", val);
	setenv(key, buf, 1);
}

static void *
acpi_map_sdt(vm_offset_t addr)
{
	/* PA == VA */
	return ((void *)addr);
}

static int
acpi_checksum(void *p, size_t length)
{
	uint8_t *bp;
	uint8_t sum;

	bp = p;
	sum = 0;
	while (length--)
		sum += *bp++;

	return (sum);
}

static void *
acpi_find_table(uint8_t *sig)
{
	int entries, i, addr_size;
	ACPI_TABLE_HEADER *sdp;
	ACPI_TABLE_RSDT *rsdt;
	ACPI_TABLE_XSDT *xsdt;
	vm_offset_t addr;

	if (rsdp == NULL)
		return (NULL);

	rsdt = (ACPI_TABLE_RSDT *)(uintptr_t)rsdp->RsdtPhysicalAddress;
	xsdt = (ACPI_TABLE_XSDT *)(uintptr_t)rsdp->XsdtPhysicalAddress;
	if (rsdp->Revision < 2) {
		sdp = (ACPI_TABLE_HEADER *)rsdt;
		addr_size = sizeof(uint32_t);
	} else {
		sdp = (ACPI_TABLE_HEADER *)xsdt;
		addr_size = sizeof(uint64_t);
	}
	entries = (sdp->Length - sizeof(ACPI_TABLE_HEADER)) / addr_size;
	for (i = 0; i < entries; i++) {
		if (addr_size == 4)
			addr = le32toh(rsdt->TableOffsetEntry[i]);
		else
			addr = le64toh(xsdt->TableOffsetEntry[i]);
		if (addr == 0)
			continue;
		sdp = (ACPI_TABLE_HEADER *)acpi_map_sdt(addr);
		if (acpi_checksum(sdp, sdp->Length)) {
			printf("RSDT entry %d (sig %.4s) is corrupt", i,
			    sdp->Signature);
			continue;
		}
		if (memcmp(sig, sdp->Signature, 4) == 0)
			return (sdp);
	}
	return (NULL);
}

/*
 * Convert the InterfaceType in the SPCR. These are encoded the same for DBG2
 * tables as well (though we don't parse those here).
 */
static const char *
acpi_uart_type(UINT8 t)
{
	static const char *types[] = {
		[0x00] = "ns8250",	/* Full 16550 */
		[0x01] = "ns8250",	/* DBGP Rev 1 16550 subset */
		[0x03] = "pl011",	/* Arm PL011 */
		[0x05] = "ns8250",	/* Nvidia 16550 */
		[0x0d] = "pl011",	/* Arm SBSA 32-bit width */
		[0x0e] = "pl011",	/* Arm SBSA generic */
		[0x12] = "ns8250",	/* 16550 defined in SerialPort */
	};

	if (t >= nitems(types))
		return (NULL);
	return (types[t]);
}

static int
acpi_uart_baud(UINT8 b)
{
	static int baud[] = { 0, -1, -1, 9600, 19200, -1, 57600, 115200 };

	if (b > 7)
		return (-1);
	return (baud[b]);
}

static int
acpi_uart_regionwidth(UINT8 rw)
{
	if (rw == 0)
		return (1);
	if (rw > 4)
		return (-1);
	return (1 << (rw - 1));
}

static const char *
acpi_uart_parity(UINT8 p)
{
	/* Some of these SPCR entires get this wrong, hard wire none */
	return ("none");
}

/*
 * See if we can find an enabled SPCR ACPI table in the static tables. If so,
 * then it describes the serial console that's been redirected to, so we know
 * that at least there's a serial console. This is most important for embedded
 * systems that don't have traidtional PC serial ports.
 *
 * All the two letter variables in this function correspond to their usage in
 * the uart(4) console string. We use io == -1 to select between I/O ports and
 * memory mapped addresses. Set both hw.uart.console and hw.uart.consol.extra
 * to communicate settings from SPCR to the kernel.
 */
static int
check_acpi_spcr(void)
{
	ACPI_TABLE_SPCR *spcr;
	int br, db, io, rs, rw, xo, pv, pd;
	uintmax_t mm;
	const char *dt, *pa;
	char *val = NULL;

	/*
	 * The SPCR is enabled when SerialPort is non-zero.  Address being zero
	 * should suffice to see if it's disabled.
	 */
	spcr = acpi_find_table(ACPI_SIG_SPCR);
	if (spcr == NULL || spcr->SerialPort.Address == 0)
		return (0);
	dt = acpi_uart_type(spcr->InterfaceType);
	if (dt == NULL)	{ 	/* Kernel can't use unknown types */
		printf("UART Type %d not known\n", spcr->InterfaceType);
		return (0);
	}

	/* I/O vs Memory mapped vs PCI device */
	io = -1;
	pv = spcr->PciVendorId;
	pd = spcr->PciDeviceId;
	if (pv == 0xffff && pd == 0xffff) {
		if (spcr->SerialPort.SpaceId == 1)
			io = spcr->SerialPort.Address;
		else {
			mm = spcr->SerialPort.Address;
			rs = ffs(spcr->SerialPort.BitWidth) - 4;
			rw = acpi_uart_regionwidth(spcr->SerialPort.AccessWidth);
		}
	} else {
		/* XXX todo: bus:device:function + flags and segment */
	}

	/* Uart settings */
	pa = acpi_uart_parity(spcr->Parity);
	db = 8;

	/*
	 * UartClkFreq is 3 and newer. We always use it then (it's only valid if
	 * it isn't 0, but if it is 0, we want to use 0 to have the kernel
	 * guess).
	 */
	if (spcr->Header.Revision <= 2)
		xo = 0;
	else
		xo = spcr->UartClkFreq;

	/*
	 * PreciseBaudrate, when non-zero, is to be preferred. It's only valid,
	 * though, for rev 4 and newer. So when it's 0 or the version is too
	 * old, we do the old-style table lookup. Otherwise we believe it.
	 */
	if (spcr->Header.Revision <= 3 || spcr->PreciseBaudrate == 0)
		br = acpi_uart_baud(spcr->BaudRate);
	else
		br = spcr->PreciseBaudrate;

	if (io != -1) {
		asprintf(&val, "db:%d,dt:%s,io:%#x,pa:%s,br:%d,xo=%d",
		    db, dt, io, pa, br, xo);
	} else if (pv != 0xffff && pd != 0xffff) {
		asprintf(&val, "db:%d,dt:%s,pv:%#x,pd:%#x,pa:%s,br:%d,xo=%d",
		    db, dt, pv, pd, pa, br, xo);
	} else {
		asprintf(&val, "db:%d,dt:%s,mm:%#jx,rs:%d,rw:%d,pa:%s,br:%d,xo=%d",
		    db, dt, mm, rs, rw, pa, br, xo);
	}
	env_setenv("hw.uart.console", EV_VOLATILE, val, NULL, NULL);
	free(val);

	return (RB_SERIAL);
}


/*
 * Parse ConOut (the list of consoles active) and see if we can find a serial
 * port and/or a video port. It would be nice to also walk the ACPI DSDT to map
 * the UID for the serial port to a port since there's no standard mapping. Also
 * check for ConIn as well. This will be enough to determine if we have serial,
 * and if we don't, we default to video. If there's a dual-console situation
 * with only ConIn defined, this will currently fail.
 */
int
parse_uefi_con_out(void)
{
	int how, rv;
	int vid_seen = 0, com_seen = 0, seen = 0;
	size_t sz;
	char buf[4096], *ep;
	EFI_DEVICE_PATH *node;
	ACPI_HID_DEVICE_PATH  *acpi;
	UART_DEVICE_PATH  *uart;
	bool pci_pending;

	/*
	 * A SPCR in the ACPI fixed tables documents a serial port used for the
	 * console. It may mirror a video console, or may be stand alone. If it
	 * is present, we return RB_SERIAL and will use it for the kernel.
	 */
	how = check_acpi_spcr();
	sz = sizeof(buf);
	rv = efi_global_getenv("ConOut", buf, &sz);
	if (rv != EFI_SUCCESS)
		rv = efi_global_getenv("ConOutDev", buf, &sz);
	if (rv != EFI_SUCCESS)
		rv = efi_global_getenv("ConIn", buf, &sz);
	if (rv != EFI_SUCCESS) {
		/*
		 * If we don't have any Con* variable use both. If we have GOP
		 * make video primary, otherwise set serial primary. In either
		 * case, try to use both the 'efi' console which will use the
		 * GOP, if present and serial. If there's a UEFI firmware that
		 * omit this, but has a serial port redirect, we'll unavoidably
		 * get doubled characters, but we'll be right in all the other
		 * more common cases.
		 */
		if (efi_has_gop())
			how |= RB_MULTIPLE;
		else
			how |= RB_MULTIPLE | RB_SERIAL;
		setenv("console", "efi,comconsole", 1);
		goto out;
	}
	ep = buf + sz;
	node = (EFI_DEVICE_PATH *)buf;
	while ((char *)node < ep) {
		if (IsDevicePathEndType(node)) {
			if (pci_pending && vid_seen == 0)
				vid_seen = ++seen;
		}
		pci_pending = false;
		if (DevicePathType(node) == ACPI_DEVICE_PATH &&
		    (DevicePathSubType(node) == ACPI_DP ||
		    DevicePathSubType(node) == ACPI_EXTENDED_DP)) {
			/* Check for Serial node */
			acpi = (void *)node;
			if (EISA_ID_TO_NUM(acpi->HID) == 0x501) {
				setenv_int("efi_8250_uid", acpi->UID);
				com_seen = ++seen;
			}
		} else if (DevicePathType(node) == MESSAGING_DEVICE_PATH &&
		    DevicePathSubType(node) == MSG_UART_DP) {
			com_seen = ++seen;
			uart = (void *)node;
			setenv_int("efi_com_speed", uart->BaudRate);
		} else if (DevicePathType(node) == ACPI_DEVICE_PATH &&
		    DevicePathSubType(node) == ACPI_ADR_DP) {
			/* Check for AcpiAdr() Node for video */
			vid_seen = ++seen;
		} else if (DevicePathType(node) == HARDWARE_DEVICE_PATH &&
		    DevicePathSubType(node) == HW_PCI_DP) {
			/*
			 * Note, vmware fusion has a funky console device
			 *	PciRoot(0x0)/Pci(0xf,0x0)
			 * which we can only detect at the end since we also
			 * have to cope with:
			 *	PciRoot(0x0)/Pci(0x1f,0x0)/Serial(0x1)
			 * so only match it if it's last.
			 */
			pci_pending = true;
		}
		node = NextDevicePathNode(node);
	}

	/*
	 * Truth table for RB_MULTIPLE | RB_SERIAL
	 * Value		Result
	 * 0			Use only video console
	 * RB_SERIAL		Use only serial console
	 * RB_MULTIPLE		Use both video and serial console
	 *			(but video is primary so gets rc messages)
	 * both			Use both video and serial console
	 *			(but serial is primary so gets rc messages)
	 *
	 * Try to honor this as best we can. If only one of serial / video
	 * found, then use that. Otherwise, use the first one we found.
	 * This also implies if we found nothing, default to video.
	 */
	how = 0;
	if (vid_seen && com_seen) {
		how |= RB_MULTIPLE;
		if (com_seen < vid_seen)
			how |= RB_SERIAL;
	} else if (com_seen)
		how |= RB_SERIAL;
out:
	return (how);
}

void
parse_loader_efi_config(EFI_HANDLE h, const char *env_fn)
{
	pdinfo_t *dp;
	struct stat st;
	int fd = -1;
	char *env = NULL;

	dp = efiblk_get_pdinfo_by_handle(h);
	if (dp == NULL)
		return;
	set_currdev_pdinfo(dp);
	if (stat(env_fn, &st) != 0)
		return;
	fd = open(env_fn, O_RDONLY);
	if (fd == -1)
		return;
	env = malloc(st.st_size + 1);
	if (env == NULL)
		goto out;
	if (read(fd, env, st.st_size) != st.st_size)
		goto out;
	env[st.st_size] = '\0';
	boot_parse_cmdline(env);
out:
	free(env);
	close(fd);
}

static void
read_loader_env(const char *name, char *def_fn, bool once)
{
	UINTN len;
	char *fn, *freeme = NULL;

	len = 0;
	fn = def_fn;
	if (efi_freebsd_getenv(name, NULL, &len) == EFI_BUFFER_TOO_SMALL) {
		freeme = fn = malloc(len + 1);
		if (fn != NULL) {
			if (efi_freebsd_getenv(name, fn, &len) != EFI_SUCCESS) {
				free(fn);
				fn = NULL;
				printf(
			    "Can't fetch FreeBSD::%s we know is there\n", name);
			} else {
				/*
				 * if tagged as 'once' delete the env variable so we
				 * only use it once.
				 */
				if (once)
					efi_freebsd_delenv(name);
				/*
				 * We malloced 1 more than len above, then redid the call.
				 * so now we have room at the end of the string to NUL terminate
				 * it here, even if the typical idium would have '- 1' here to
				 * not overflow. len should be the same on return both times.
				 */
				fn[len] = '\0';
			}
		} else {
			printf(
		    "Can't allocate %d bytes to fetch FreeBSD::%s env var\n",
			    len, name);
		}
	}
	if (fn) {
		printf("    Reading loader env vars from %s\n", fn);
		parse_loader_efi_config(boot_img->DeviceHandle, fn);
	}

	free(freeme);
}

caddr_t
ptov(uintptr_t x)
{
	return ((caddr_t)x);
}

static void
efi_smbios_detect(void)
{
	VOID *smbios_v2_ptr = NULL;
	UINTN k;

	for (k = 0; k < ST->NumberOfTableEntries; k++) {
		EFI_GUID *guid;
		VOID *const VT = ST->ConfigurationTable[k].VendorTable;
		char buf[40];
		bool is_smbios_v2, is_smbios_v3;

		guid = &ST->ConfigurationTable[k].VendorGuid;
		is_smbios_v2 = memcmp(guid, &smbios, sizeof(*guid)) == 0;
		is_smbios_v3 = memcmp(guid, &smbios3, sizeof(*guid)) == 0;

		if (!is_smbios_v2 && !is_smbios_v3)
			continue;

		snprintf(buf, sizeof(buf), "%p", VT);
		setenv("hint.smbios.0.mem", buf, 1);
		if (is_smbios_v2)
			/*
			 * We will parse a v2 table only if we don't find a v3
			 * table.  In the meantime, store the address.
			 */
			smbios_v2_ptr = VT;
		else if (smbios_detect(VT) != NULL)
			/* v3 parsing succeeded, we are done. */
			return;
	}
	if (smbios_v2_ptr != NULL)
		(void)smbios_detect(smbios_v2_ptr);
}

static void
set_boot_policy(void)
{
	const char *policy;

	if ((policy = getenv("boot_policy")) == NULL)
		return;
	for (int i = 0; i < nitems(policy_map); i++) {
		if (strcmp(policy, policy_map[i]) == 0) {
			boot_policy = i;
			return;
		}
	}
	printf("Unknown boot_policy '%s', defaulting to %s\n",
	    policy, policy_map[boot_policy]);
}

static bool
is_efi_netboot(void)
{
	EFI_DEVICE_PATH *devpath;
	uint8_t mac[6];

	devpath = efi_lookup_devpath(boot_img->DeviceHandle);
	return (efi_devpath_get_mac(devpath, mac));
}

static bool
fwsetup_supported(void)
{
	UINT64 osind;
	size_t sz;

	/* Older firmware provides UINT32, newer UINT64. */
	osind = 0;
	sz = sizeof(osind);
	if (efi_global_getenv("OsIndicationsSupported", &osind, &sz) !=
	    EFI_SUCCESS)
		return (false);
	return ((osind & EFI_OS_INDICATIONS_BOOT_TO_FW_UI) != 0);
}

/*
 * efihttp_dev is always a single, self-referential registration
 * (efihttp_dev_init() -- exactly one handle, unit 0, meaning "the http
 * device we booted from") with no relation to efinet_dev's own unit
 * numbering, so treating a match on it as an efinet unit directly would
 * silently collapse to 0 regardless of which NIC actually booted.
 *
 * On UEFI network stacks where the HTTP Service Binding Protocol is
 * installed on the same handle as the underlying NIC's Simple Network
 * Protocol (EDK2's NetworkPkg does this: MNP/IP4/TCP4/HTTP service
 * bindings all layer onto the one root handle via ConnectController,
 * only CreateChild() spins up a new one), that handle is *also* one of
 * efinet_dev's own registered entries -- just filed under a different
 * unit number in a disjoint counter. Cross-reference via efi_find_handle(),
 * which is keyed by (devsw, unit) and so is unambiguous in both
 * directions, unlike efi_handle_lookup()'s keyed-by-handle reverse search,
 * which would just return whichever devsw got registered first for a
 * handle shared across two of them (see conf.c's device list, where
 * efihttp_dev is registered ahead of efinet_dev).
 *
 * Returns the efinet_dev unit on success, -1 if this handle's HTTP boot
 * stack doesn't share a handle with any registered efinet_dev entry
 * (e.g. a firmware that gives HTTP its own child handle instead) --
 * callers should keep trying other candidates rather than assume unit 0.
 */
static int
efihttp_unit_to_efinet_unit(int httpunit)
{
	EFI_HANDLE h, hn;
	int i;

	h = efi_find_handle(&efihttp_dev, httpunit);
	if (h == NULL)
		return (-1);
	for (i = 0; (hn = efi_find_handle(&efinet_dev, i)) != NULL; i++) {
		if (hn == h)
			return (i);
	}
	return (-1);
}

/*
 * Find the net unit that booted us, so DHCP-triggered downloads (eg the
 * initmd) go out the same NIC, not just whichever one enumerated first.
 * Mirrors find_currdev()'s boot-device resolution, but net-only and usable
 * before find_currdev() runs.
 */
int
boot_nic_unit(int *unitp)
{
	struct devsw *dev;
	EFI_DEVICE_PATH *devpath, *copy;
	EFI_HANDLE h;
	uint64_t extra;
	int unit;

	if (efi_handle_lookup(boot_img->DeviceHandle, &dev, unitp, &extra) == 0) {
		if (dev == &efinet_dev)
			return (0);
		if (dev == &efihttp_dev &&
		    (unit = efihttp_unit_to_efinet_unit(*unitp)) != -1) {
			*unitp = unit;
			return (0);
		}
	}

	copy = NULL;
	devpath = efi_lookup_image_devpath(IH);
	while (devpath != NULL) {
		h = efi_devpath_handle(devpath);
		if (h == NULL)
			break;

		free(copy);
		copy = NULL;

		if (efi_handle_lookup(h, &dev, unitp, &extra) == 0) {
			if (dev == &efinet_dev) {
				free(copy);
				return (0);
			}
			if (dev == &efihttp_dev &&
			    (unit = efihttp_unit_to_efinet_unit(*unitp)) != -1) {
				*unitp = unit;
				free(copy);
				return (0);
			}
		}

		devpath = efi_lookup_devpath(h);
		if (devpath != NULL) {
			copy = efi_devpath_trim(devpath);
			devpath = copy;
		}
	}
	free(copy);
	return (ENOENT);
}

EFI_STATUS
main(int argc, CHAR16 *argv[])
{
	int howto, i, uhowto;
	bool has_ipxe, has_kbd;
	char *s;
	EFI_DEVICE_PATH *imgpath;
	CHAR16 *text;
	EFI_STATUS rv;
	size_t sz, bisz = 0;
	UINT16 boot_order[100];
	char boot_info[4096];
	char buf[32];
	bool uefi_boot_mgr;

#if !defined(__arm__)
	efi_smbios_detect();
#endif

        /* Get our loaded image protocol interface structure. */
	(void)OpenProtocolByHandle(IH, &imgid, (void **)&boot_img);

	/* Report the RSDP early. */
	acpi_detect();

	if (fwsetup_supported())
		feature_enable(FEATURE_FW_SETUP);

#ifdef LOADER_VERIEXEC
	/* tell boot_setenv to be careful */
	set_check_restricted(true);
#endif

	/*
	 * Chicken-and-egg problem; we want to have console output early, but
	 * some console attributes may depend on reading from eg. the boot
	 * device, which we can't do yet.  We can use printf() etc. once this is
	 * done. So, we set it to the efi console, then call console init. This
	 * gets us printf early, but also primes the pump for all future console
	 * changes to take effect, regardless of where they come from.
	 */
	setenv("console", "efi", 1);
	uhowto = parse_uefi_con_out();
#if defined(__riscv)
	/*
	 * This workaround likely is papering over a real issue
	 */
	if ((uhowto & RB_SERIAL) != 0)
		setenv("console", "comconsole", 1);
#endif
	cons_probe();

	/* Set print_delay variable to have hooks in place. */
	env_setenv("print_delay", EV_VOLATILE, "", setprint_delay, env_nounset);

	/* Set up currdev variable to have hooks in place. */
	env_setenv("currdev", EV_VOLATILE, "", gen_setcurrdev, env_nounset);

	/* Init the time source */
	efi_time_init();

	/*
	 * Initialise the block cache. Set the upper limit.
	 */
	bcache_init(32768, 512);

	/*
	 * Scan the command line args for memdisk=<url> and download that image
	 * to install as a ramdisk. This needs to be done before we scan the
	 * handles because it installs a handle and creates the right ACPI
	 * tables for the kernel to find it.
	 */
	has_ipxe = maybe_download_ramdisk(argc, argv);

	/*
	 * Scan the BLOCK IO MEDIA handles then
	 * march through the device switch probing for things.
	 */
	i = efipart_inithandles();
	if (i != 0 && i != ENOENT) {
		printf("efipart_inithandles failed with ERRNO %d, expect "
		    "failures\n", i);
	}

	/*
	 * Scan all the VirtualDisks, passing them along to the FreeBSD kernel.
	 */
	efiblk_memdisk_preload();

	/*
	 * Parse command line arguments before any operation that may configure
	 * the network so DHCP overrides are available on the first attempt.
	 */
	howto = parse_args(argc, argv);

	/*
	 * We want to initialize after giving loader args a chance to elect a
	 * different console than what we autodetect, but we need efinet to
	 * have initialized before netbooting an initmd has any chance of
	 * working.
	 */
	devinit();

#ifdef LOADER_ACPI_SUPPORT
	int ret = 0;

	/* Initialize ACPI Subsystem and Tables. */
	if ((ret = init_acpi()) != 0) {
		printf("Failed to initialize ACPI\n.");
	}

	lacpi_interp_ref();
#endif

	/*
	 * If we didn't find a ipxe image, and we're netbooting, try to
	 * download an initmd that the dhcp server tells us about.
	 */
	if (!has_ipxe && is_efi_netboot())
		maybe_download_initmd();

	/*
	 * Detect console settings two different ways: one via the command
	 * args (eg -h) or via the UEFI ConOut variable.
	 */
	has_kbd = has_keyboard();
	if (!has_kbd && (howto & RB_PROBE))
		howto |= RB_SERIAL | RB_MULTIPLE;
	howto &= ~RB_PROBE;

	/*
	 * Read additional environment variables from the boot device's
	 * "LoaderEnv" file. Any boot loader environment variable may be set
	 * there, which are subtly different than loader.conf variables. Only
	 * the 'simple' ones may be set so things like foo_load="YES" won't work
	 * for two reasons.  First, the parser is simplistic and doesn't grok
	 * quotes.  Second, because the variables that cause an action to happen
	 * are parsed by the lua, 4th or whatever code that's not yet
	 * loaded. This is relative to the root directory when loader.efi is
	 * loaded off the UFS root drive (when chain booted), or from the ESP
	 * when directly loaded by the BIOS.
	 *
	 * We also read in NextLoaderEnv if it was specified. This allows next boot
	 * functionality to be implemented and to override anything in LoaderEnv.
	 */
	read_loader_env("LoaderEnv", "/efi/freebsd/loader.env", false);
	read_loader_env("NextLoaderEnv", NULL, true);

	set_boot_policy();

	/*
	 * We now have two notions of console. howto should be viewed as
	 * overrides. If console is already set, don't set it again.
	 */
#define	VIDEO_ONLY	0
#define	SERIAL_ONLY	RB_SERIAL
#define	VID_SER_BOTH	RB_MULTIPLE
#define	SER_VID_BOTH	(RB_SERIAL | RB_MULTIPLE)
#define	CON_MASK	(RB_SERIAL | RB_MULTIPLE)
	if (strcmp(getenv("console"), "efi") == 0) {
		if ((howto & CON_MASK) == 0) {
			/* No override, uhowto is controlling and efi cons is perfect */
			howto = howto | (uhowto & CON_MASK);
		} else if ((howto & CON_MASK) == (uhowto & CON_MASK)) {
			/* override matches what UEFI told us, efi console is perfect */
		} else if ((uhowto & (CON_MASK)) != 0) {
			/*
			 * We detected a serial console on ConOut. All possible
			 * overrides include serial. We can't really override what efi
			 * gives us, so we use it knowing it's the best choice.
			 */
			/* Do nothing */
		} else {
			/*
			 * We detected some kind of serial in the override, but ConOut
			 * has no serial, so we have to sort out which case it really is.
			 */
			switch (howto & CON_MASK) {
			case SERIAL_ONLY:
				setenv("console", "comconsole", 1);
				break;
			case VID_SER_BOTH:
				setenv("console", "efi,comconsole", 1);
				break;
			case SER_VID_BOTH:
				setenv("console", "comconsole,efi", 1);
				break;
				/* case VIDEO_ONLY can't happen -- it's the first if above */
			}
		}
	}

	/*
	 * howto is set now how we want to export the flags to the kernel, so
	 * set the env based on it.
	 */
	boot_howto_to_env(howto);

	if (efi_copy_init())
		return (EFI_BUFFER_TOO_SMALL);

	if ((s = getenv("fail_timeout")) != NULL)
		fail_timeout = strtol(s, NULL, 10);

	printf("%s\n", bootprog_info);
	printf("   Command line arguments:");
	for (i = 0; i < argc; i++)
		printf(" %S", argv[i]);
	printf("\n");

	printf("   Image base: 0x%lx\n", (unsigned long)boot_img->ImageBase);
	printf("   EFI version: %d.%02d\n", ST->Hdr.Revision >> 16,
	    ST->Hdr.Revision & 0xffff);
	printf("   EFI Firmware: %S (rev %d.%02d)\n", ST->FirmwareVendor,
	    ST->FirmwareRevision >> 16, ST->FirmwareRevision & 0xffff);
	printf("   Console: %s (%#x)\n", getenv("console"), howto);

	/* Determine the devpath of our image so we can prefer it. */
	text = efi_devpath_name(boot_img->FilePath);
	if (text != NULL) {
		printf("   Load Path: %S\n", text);
		efi_setenv_freebsd_wcs("LoaderPath", text);
		efi_free_devpath_name(text);
	}

	rv = OpenProtocolByHandle(boot_img->DeviceHandle, &devid,
	    (void **)&imgpath);
	if (rv == EFI_SUCCESS) {
		text = efi_devpath_name(imgpath);
		if (text != NULL) {
			printf("   Load Device: %S\n", text);
			efi_setenv_freebsd_wcs("LoaderDev", text);
			efi_free_devpath_name(text);
		}
	}

	if (getenv("uefi_ignore_boot_mgr") != NULL) {
		printf("    Ignoring UEFI boot manager\n");
		uefi_boot_mgr = false;
	} else {
		uefi_boot_mgr = true;
		boot_current = 0;
		sz = sizeof(boot_current);
		rv = efi_global_getenv("BootCurrent", &boot_current, &sz);
		if (rv == EFI_SUCCESS)
			printf("   BootCurrent: %04x\n", boot_current);
		else {
			boot_current = 0xffff;
			uefi_boot_mgr = false;
		}

		sz = sizeof(boot_order);
		rv = efi_global_getenv("BootOrder", &boot_order, &sz);
		if (rv == EFI_SUCCESS) {
			printf("   BootOrder:");
			for (i = 0; i < sz / sizeof(boot_order[0]); i++)
				printf(" %04x%s", boot_order[i],
				    boot_order[i] == boot_current ? "[*]" : "");
			printf("\n");
		} else if (uefi_boot_mgr) {
			/*
			 * u-boot doesn't set BootOrder, but otherwise participates in the
			 * boot manager protocol. So we fake it here and don't consider it
			 * a failure.
			 */
			boot_order[0] = boot_current;
		}
	}

	/*
	 * Next, find the boot info structure the UEFI boot manager is
	 * supposed to setup. We need this so we can walk through it to
	 * find where we are in the booting process and what to try to
	 * boot next.
	 */
	if (uefi_boot_mgr) {
		snprintf(buf, sizeof(buf), "Boot%04X", boot_current);
		sz = sizeof(boot_info);
		rv = efi_global_getenv(buf, &boot_info, &sz);
		if (rv == EFI_SUCCESS)
			bisz = sz;
		else
			uefi_boot_mgr = false;
	}

	/*
	 * Disable the watchdog timer. By default the boot manager sets
	 * the timer to 5 minutes before invoking a boot option. If we
	 * want to return to the boot manager, we have to disable the
	 * watchdog timer and since we're an interactive program, we don't
	 * want to wait until the user types "quit". The timer may have
	 * fired by then. We don't care if this fails. It does not prevent
	 * normal functioning in any way...
	 */
	BS->SetWatchdogTimer(0, 0, 0, NULL);

	/*
	 * Initialize the trusted/forbidden certificates from UEFI.
	 * They will be later used to verify the manifest(s),
	 * which should contain hashes of verified files.
	 * This needs to be initialized before any configuration files
	 * are loaded.
	 */
#ifdef EFI_SECUREBOOT
	ve_efi_init();
#endif

	/*
	 * Try and find a good currdev based on the image that was booted.
	 * It might be desirable here to have a short pause to allow falling
	 * through to the boot loader instead of returning instantly to follow
	 * the boot protocol and also allow an escape hatch for users wishing
	 * to try something different.
	 */
	if (find_currdev(uefi_boot_mgr, boot_info, bisz) != 0)
		if (uefi_boot_mgr &&
		    !interactive_interrupt("Failed to find bootable partition"))
			return (EFI_NOT_FOUND);

	autoload_font(false);	/* Set up the font list for console. */
	efi_init_environment();

	interact();			/* doesn't return */

	return (EFI_SUCCESS);		/* keep compiler happy */
}

COMMAND_SET(efi_seed_entropy, "efi-seed-entropy", "try to get entropy from the EFI RNG", command_seed_entropy);

static int
command_seed_entropy(int argc, char *argv[])
{
	EFI_STATUS status;
	EFI_RNG_PROTOCOL *rng;
	unsigned int size_efi = RANDOM_FORTUNA_DEFPOOLSIZE * RANDOM_FORTUNA_NPOOLS;
	unsigned int size = RANDOM_FORTUNA_DEFPOOLSIZE * RANDOM_FORTUNA_NPOOLS;
	void *buf_efi;
	void *buf;

	if (argc > 1) {
		size_efi = strtol(argv[1], NULL, 0);

		/* Don't *compress* the entropy we get from EFI. */
		if (size_efi > size)
			size = size_efi;

		/*
		 * If the amount of entropy we get from EFI is less than the
		 * size of a single Fortuna pool -- i.e. not enough to ensure
		 * that Fortuna is safely seeded -- don't expand it since we
		 * don't want to trick Fortuna into thinking that it has been
		 * safely seeded when it has not.
		 */
		if (size_efi < RANDOM_FORTUNA_DEFPOOLSIZE)
			size = size_efi;
	}

	status = BS->LocateProtocol(&rng_guid, NULL, (VOID **)&rng);
	if (status != EFI_SUCCESS) {
		command_errmsg = "RNG protocol not found";
		return (CMD_ERROR);
	}

	if ((buf = malloc(size)) == NULL) {
		command_errmsg = "out of memory";
		return (CMD_ERROR);
	}

	if ((buf_efi = malloc(size_efi)) == NULL) {
		free(buf);
		command_errmsg = "out of memory";
		return (CMD_ERROR);
	}

	TSENTER2("rng->GetRNG");
	status = rng->GetRNG(rng, NULL, size_efi, (UINT8 *)buf_efi);
	TSEXIT();
	if (status != EFI_SUCCESS) {
		free(buf_efi);
		free(buf);
		command_errmsg = "GetRNG failed";
		return (CMD_ERROR);
	}
	if (size_efi < size)
		pkcs5v2_genkey_raw(buf, size, "", 0, buf_efi, size_efi, 1);
	else
		memcpy(buf, buf_efi, size);

	if (file_addbuf("efi_rng_seed", "boot_entropy_platform", size, buf) != 0) {
		free(buf_efi);
		free(buf);
		return (CMD_ERROR);
	}

	explicit_bzero(buf_efi, size_efi);
	free(buf_efi);
	free(buf);
	return (CMD_OK);
}

COMMAND_SET(poweroff, "poweroff", "power off the system", command_poweroff);
COMMAND_SET(halt, "halt", "power off the system", command_poweroff);

static int
command_poweroff(int argc __unused, char *argv[] __unused)
{
	int i;

	for (i = 0; devsw[i] != NULL; ++i)
		if (devsw[i]->dv_cleanup != NULL)
			(devsw[i]->dv_cleanup)();

	RS->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);

	/* NOTREACHED */
	return (CMD_ERROR);
}

COMMAND_SET(reboot, "reboot", "reboot the system", command_reboot);

static int
command_reboot(int argc, char *argv[])
{
	int i;

	for (i = 0; devsw[i] != NULL; ++i)
		if (devsw[i]->dv_cleanup != NULL)
			(devsw[i]->dv_cleanup)();

	RS->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);

	/* NOTREACHED */
	return (CMD_ERROR);
}

COMMAND_SET(fwsetup, "fwsetup", "reboot into the firmware setup UI",
    command_fwsetup);

static int
command_fwsetup(int argc __unused, char *argv[] __unused)
{
	UINT64 osind;
	size_t sz;
	EFI_STATUS status;
	int i;

	if (!fwsetup_supported()) {
		command_errmsg =
		    "firmware does not support booting into its setup UI";
		return (CMD_ERROR);
	}

	/* Preserve any other indications already pending. */
	osind = 0;
	sz = sizeof(osind);
	if (efi_global_getenv("OsIndications", &osind, &sz) != EFI_SUCCESS)
		osind = 0;
	osind |= EFI_OS_INDICATIONS_BOOT_TO_FW_UI;
	status = efi_setenv(&globalvar, "OsIndications",
	    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
		EFI_VARIABLE_RUNTIME_ACCESS,
	    &osind, sizeof(osind));
	if (EFI_ERROR(status)) {
		snprintf(command_errbuf, sizeof(command_errbuf),
		    "failed to set OsIndications: error %lu",
		    DECODE_ERROR(status));
		return (CMD_ERROR);
	}

	for (i = 0; devsw[i] != NULL; ++i)
		if (devsw[i]->dv_cleanup != NULL)
			(devsw[i]->dv_cleanup)();

	RS->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);

	/* NOTREACHED */
	return (CMD_ERROR);
}

COMMAND_SET(memmap, "memmap", "print memory map", command_memmap);

static int
command_memmap(int argc __unused, char *argv[] __unused)
{
	UINTN sz;
	EFI_MEMORY_DESCRIPTOR *map, *p;
	UINTN key, dsz;
	UINT32 dver;
	EFI_STATUS status;
	int i, ndesc;
	char line[80];

	sz = 0;
	status = BS->GetMemoryMap(&sz, 0, &key, &dsz, &dver);
	if (status != EFI_BUFFER_TOO_SMALL) {
		printf("Can't determine memory map size\n");
		return (CMD_ERROR);
	}
	map = malloc(sz);
	status = BS->GetMemoryMap(&sz, map, &key, &dsz, &dver);
	if (EFI_ERROR(status)) {
		printf("Can't read memory map\n");
		return (CMD_ERROR);
	}

	ndesc = sz / dsz;
	snprintf(line, sizeof(line), "%23s %12s %12s %8s %4s\n",
	    "Type", "Physical", "Virtual", "#Pages", "Attr");
	pager_open();
	if (pager_output(line)) {
		pager_close();
		return (CMD_OK);
	}

	for (i = 0, p = map; i < ndesc;
	     i++, p = NextMemoryDescriptor(p, dsz)) {
		snprintf(line, sizeof(line), "%23s %012jx %012jx %08jx ",
		    efi_memory_type(p->Type), (uintmax_t)p->PhysicalStart,
		    (uintmax_t)p->VirtualStart, (uintmax_t)p->NumberOfPages);
		if (pager_output(line))
			break;

		if (p->Attribute & EFI_MEMORY_UC)
			printf("UC ");
		if (p->Attribute & EFI_MEMORY_WC)
			printf("WC ");
		if (p->Attribute & EFI_MEMORY_WT)
			printf("WT ");
		if (p->Attribute & EFI_MEMORY_WB)
			printf("WB ");
		if (p->Attribute & EFI_MEMORY_UCE)
			printf("UCE ");
		if (p->Attribute & EFI_MEMORY_WP)
			printf("WP ");
		if (p->Attribute & EFI_MEMORY_RP)
			printf("RP ");
		if (p->Attribute & EFI_MEMORY_XP)
			printf("XP ");
		if (p->Attribute & EFI_MEMORY_NV)
			printf("NV ");
		if (p->Attribute & EFI_MEMORY_MORE_RELIABLE)
			printf("MR ");
		if (p->Attribute & EFI_MEMORY_RO)
			printf("RO ");
		if (pager_output("\n"))
			break;
	}

	pager_close();
	return (CMD_OK);
}

COMMAND_SET(configuration, "configuration", "print configuration tables",
    command_configuration);

static int
command_configuration(int argc, char *argv[])
{
	UINTN i;
	char *name;

	printf("NumberOfTableEntries=%lu\n",
		(unsigned long)ST->NumberOfTableEntries);

	for (i = 0; i < ST->NumberOfTableEntries; i++) {
		EFI_GUID *guid;

		printf("  ");
		guid = &ST->ConfigurationTable[i].VendorGuid;

		if (efi_guid_to_name(guid, &name) == true) {
			printf(name);
			free(name);
		} else {
			printf("Error while translating UUID to name");
		}
		printf(" at %p\n", ST->ConfigurationTable[i].VendorTable);
	}

	return (CMD_OK);
}


COMMAND_SET(mode, "mode", "change or display EFI text modes", command_mode);

static int
command_mode(int argc, char *argv[])
{
	UINTN cols, rows;
	unsigned int mode;
	int i;
	char *cp;
	EFI_STATUS status;
	SIMPLE_TEXT_OUTPUT_INTERFACE *conout;

	conout = ST->ConOut;

	if (argc > 1) {
		mode = strtol(argv[1], &cp, 0);
		if (cp[0] != '\0') {
			printf("Invalid mode\n");
			return (CMD_ERROR);
		}
		status = conout->QueryMode(conout, mode, &cols, &rows);
		if (EFI_ERROR(status)) {
			printf("invalid mode %d\n", mode);
			return (CMD_ERROR);
		}
		status = conout->SetMode(conout, mode);
		if (EFI_ERROR(status)) {
			printf("couldn't set mode %d\n", mode);
			return (CMD_ERROR);
		}
		(void) cons_update_mode(true);
		return (CMD_OK);
	}

	printf("Current mode: %d\n", conout->Mode->Mode);
	for (i = 0; i <= conout->Mode->MaxMode; i++) {
		status = conout->QueryMode(conout, i, &cols, &rows);
		if (EFI_ERROR(status))
			continue;
		printf("Mode %d: %u columns, %u rows\n", i, (unsigned)cols,
		    (unsigned)rows);
	}

	if (i != 0)
		printf("Select a mode with the command \"mode <number>\"\n");

	return (CMD_OK);
}

COMMAND_SET(lsefi, "lsefi", "list EFI handles", command_lsefi);

static void
lsefi_print_handle_info(EFI_HANDLE handle)
{
	EFI_DEVICE_PATH *devpath;
	EFI_DEVICE_PATH *imagepath;
	CHAR16 *dp_name;

	imagepath = efi_lookup_image_devpath(handle);
	if (imagepath != NULL) {
		dp_name = efi_devpath_name(imagepath);
		printf("Handle for image %S", dp_name);
		efi_free_devpath_name(dp_name);
		return;
	}
	devpath = efi_lookup_devpath(handle);
	if (devpath != NULL) {
		dp_name = efi_devpath_name(devpath);
		printf("Handle for device %S", dp_name);
		efi_free_devpath_name(dp_name);
		return;
	}
	printf("Handle %p", handle);
}

static int
command_lsefi(int argc __unused, char *argv[] __unused)
{
	char *name;
	EFI_HANDLE *buffer = NULL;
	EFI_HANDLE handle;
	UINTN bufsz = 0, i, j;
	EFI_STATUS status;
	int ret = 0;

	status = BS->LocateHandle(AllHandles, NULL, NULL, &bufsz, buffer);
	if (status != EFI_BUFFER_TOO_SMALL) {
		snprintf(command_errbuf, sizeof (command_errbuf),
		    "unexpected error: %lld", (long long)status);
		return (CMD_ERROR);
	}
	if ((buffer = malloc(bufsz)) == NULL) {
		sprintf(command_errbuf, "out of memory");
		return (CMD_ERROR);
	}

	status = BS->LocateHandle(AllHandles, NULL, NULL, &bufsz, buffer);
	if (EFI_ERROR(status)) {
		free(buffer);
		snprintf(command_errbuf, sizeof (command_errbuf),
		    "LocateHandle() error: %lld", (long long)status);
		return (CMD_ERROR);
	}

	pager_open();
	for (i = 0; i < (bufsz / sizeof (EFI_HANDLE)); i++) {
		UINTN nproto = 0;
		EFI_GUID **protocols = NULL;

		handle = buffer[i];
		lsefi_print_handle_info(handle);
		if (pager_output("\n"))
			break;
		/* device path */

		status = BS->ProtocolsPerHandle(handle, &protocols, &nproto);
		if (EFI_ERROR(status)) {
			snprintf(command_errbuf, sizeof (command_errbuf),
			    "ProtocolsPerHandle() error: %lld",
			    (long long)status);
			continue;
		}

		for (j = 0; j < nproto; j++) {
			if (efi_guid_to_name(protocols[j], &name) == true) {
				printf("  %s", name);
				free(name);
			} else {
				printf("Error while translating UUID to name");
			}
			if ((ret = pager_output("\n")) != 0)
				break;
		}
		BS->FreePool(protocols);
		if (ret != 0)
			break;
	}
	pager_close();
	free(buffer);
	return (CMD_OK);
}

#ifdef LOADER_FDT_SUPPORT
extern int command_fdt_internal(int argc, char *argv[]);

/*
 * Since proper fdt command handling function is defined in fdt_loader_cmd.c,
 * and declaring it as extern is in contradiction with COMMAND_SET() macro
 * (which uses static pointer), we're defining wrapper function, which
 * calls the proper fdt handling routine.
 */
static int
command_fdt(int argc, char *argv[])
{

	return (command_fdt_internal(argc, argv));
}

COMMAND_SET(fdt, "fdt", "flattened device tree handling", command_fdt);
#endif

/*
 * Chain load another efi loader.
 */
static int
command_chain(int argc, char *argv[])
{
	EFI_GUID LoadedImageGUID = LOADED_IMAGE_PROTOCOL;
	EFI_HANDLE loaderhandle;
	EFI_LOADED_IMAGE *loaded_image;
	UINTN ExitDataSize;
	CHAR16 *ExitData = NULL;
	EFI_STATUS status;
	struct stat st;
	struct devdesc *dev;
	char *name, *path;
	void *buf;
	int fd;

	if (argc < 2) {
		command_errmsg = "wrong number of arguments";
		return (CMD_ERROR);
	}

	name = argv[1];

	if ((fd = open(name, O_RDONLY)) < 0) {
		command_errmsg = "no such file";
		return (CMD_ERROR);
	}

#ifdef LOADER_VERIEXEC
	if (verify_file(fd, name, 0, VE_MUST, __func__) < 0) {
		sprintf(command_errbuf, "can't verify: %s", name);
		close(fd);
		return (CMD_ERROR);
	}
#endif

	if (fstat(fd, &st) < 0) {
		command_errmsg = "stat failed";
		close(fd);
		return (CMD_ERROR);
	}

	status = BS->AllocatePool(EfiLoaderCode, (UINTN)st.st_size, &buf);
	if (status != EFI_SUCCESS) {
		command_errmsg = "failed to allocate buffer";
		close(fd);
		return (CMD_ERROR);
	}
	if (read(fd, buf, st.st_size) != st.st_size) {
		command_errmsg = "error while reading the file";
		(void)BS->FreePool(buf);
		close(fd);
		return (CMD_ERROR);
	}
	close(fd);
	status = BS->LoadImage(FALSE, IH, NULL, buf, st.st_size, &loaderhandle);
	(void)BS->FreePool(buf);
	if (status != EFI_SUCCESS) {
		command_errmsg = "LoadImage failed";
		return (CMD_ERROR);
	}
	status = OpenProtocolByHandle(loaderhandle, &LoadedImageGUID,
	    (void **)&loaded_image);

	if (argc > 2) {
		int i, len = 0;
		CHAR16 *argp;

		for (i = 2; i < argc; i++)
			len += strlen(argv[i]) + 1;

		len *= sizeof (*argp);
		loaded_image->LoadOptions = argp = malloc (len);
		loaded_image->LoadOptionsSize = len;
		for (i = 2; i < argc; i++) {
			char *ptr = argv[i];
			while (*ptr)
				*(argp++) = *(ptr++);
			*(argp++) = ' ';
		}
		*(--argp) = 0;
	}

	if (efi_getdev((void **)&dev, name, (const char **)&path) == 0) {
#ifdef EFI_ZFS_BOOT
		struct zfs_devdesc *z_dev;
#endif
		struct disk_devdesc *d_dev;
		pdinfo_t *hd, *pd;

		switch (dev->d_dev->dv_type) {
#ifdef EFI_ZFS_BOOT
		case DEVT_ZFS:
			z_dev = (struct zfs_devdesc *)dev;
			loaded_image->DeviceHandle =
			    efizfs_get_handle_by_guid(z_dev->pool_guid);
			break;
#endif
		case DEVT_NET:
			loaded_image->DeviceHandle =
			    efi_find_handle(dev->d_dev, dev->d_unit);
			break;
		default:
			/*
			 * efiblk_get_pdinfo() returns NULL for anything not
			 * backed by an efipart_* handle -- e.g. md0:/vdisk0:,
			 * or a disk/slice/partition number that doesn't
			 * exist -- and loaded_image->DeviceHandle is left at
			 * whatever LoadImage() already set.
			 */
			hd = efiblk_get_pdinfo(dev);
			if (hd == NULL)
				break;
			if (STAILQ_EMPTY(&hd->pd_part)) {
				loaded_image->DeviceHandle = hd->pd_handle;
				break;
			}
			d_dev = (struct disk_devdesc *)dev;
			STAILQ_FOREACH(pd, &hd->pd_part, pd_link) {
				/*
				 * d_partition should be 255
				 */
				if (pd->pd_unit == (uint32_t)d_dev->d_slice) {
					loaded_image->DeviceHandle =
					    pd->pd_handle;
					break;
				}
			}
			break;
		}
	}

	dev_cleanup();

	status = BS->StartImage(loaderhandle, &ExitDataSize, &ExitData);
	if (status != EFI_SUCCESS) {
		printf("StartImage failed (%lu)", DECODE_ERROR(status));
		if (ExitData != NULL) {
			printf(": %S", ExitData);
			BS->FreePool(ExitData);
		}
		putchar('\n');
		command_errmsg = "";
		free(loaded_image->LoadOptions);
		loaded_image->LoadOptions = NULL;
		status = BS->UnloadImage(loaded_image);
		return (CMD_ERROR);
	}

	return (CMD_ERROR);	/* not reached */
}

COMMAND_SET(chain, "chain", "chain load file", command_chain);

#if defined(LOADER_NET_SUPPORT)
extern struct in_addr servip;
static int
command_netserver(int argc, char *argv[])
{
	char *proto;
	n_long rootaddr;

	if (argc > 2) {
		command_errmsg = "wrong number of arguments";
		return (CMD_ERROR);
	}
	if (argc < 2) {
		proto = netproto == NET_TFTP ? "tftp://" : "nfs://";
		printf("Netserver URI: %s%s%s\n", proto, intoa(rootip.s_addr),
		    rootpath);
		return (CMD_OK);
	}
	if (argc == 2) {
		strncpy(rootpath, argv[1], sizeof(rootpath));
		rootpath[sizeof(rootpath) -1] = '\0';
		if ((rootaddr = net_parse_rootpath()) != INADDR_NONE)
			servip.s_addr = rootip.s_addr = rootaddr;
		return (CMD_OK);
	}
	return (CMD_ERROR);	/* not reached */

}

COMMAND_SET(netserver, "netserver", "change or display netserver URI",
    command_netserver);
#endif

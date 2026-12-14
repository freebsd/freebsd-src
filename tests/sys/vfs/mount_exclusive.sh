#
# Copyright (c) 2026 Rubicon Communications, LLC (Netgate)
#
# SPDX-License-Identifier: BSD-2-Clause
#
# A device carries at most one mounted file system: each file system claims
# the device through si_mountpt, and a second mount from it fails with
# EBUSY.  Each file system also sets BO_NOBUFS on the devfs vnode of its
# device, so a file system that reads through that vnode without the claim
# trips an INVARIANTS assertion in buf_vlist_find_or_add().
#
# Each test mounts one file system from an md(4) device and then tries
# every available file system on top of it, read-only and read-write.  The
# read-only attempts matter most: without the claim, GEOM refuses a
# read-write mount over a read-write one with EPERM, but lets a read-only
# one through.
#
# over_ufs_snapshot repeats over_ufs with a snapshot on the first mount.
# ffs keeps the snapshot state of a device in its cdev, so a second mount
# must give up on the claim before it looks at that state.
#

ALL_FS="cd9660 ext2fs msdosfs udf ufs"

common_head()
{
	atf_set "require.user" "root"
	atf_set "require.progs" "mdconfig $1"
}

# Load the module of file system type $1 if the kernel lacks it.
load_fs()
{
	kldstat -q -m $1 || kldload -n $1
}

need_fs()
{
	load_fs $1 || atf_skip "file system $1 is not available"
}

# Create an image file of type $1 and attach it as ${dev}.
make_fs()
{
	local fs=$1

	case ${fs} in
	cd9660)
		atf_check mkdir isodir
		echo hello > isodir/hello
		atf_check makefs -t cd9660 fs.img isodir
		;;
	ext2fs)
		atf_check truncate -s 64m fs.img
		atf_check -o ignore -e ignore mke2fs -q -F -t ext2 fs.img
		;;
	udf)
		atf_check mkdir isodir
		echo hello > isodir/hello
		atf_check -o ignore -e ignore mkisofs -udf -o fs.img isodir
		;;
	*)
		atf_check truncate -s 64m fs.img
		;;
	esac
	atf_check -o save:md mdconfig -a -t vnode -f fs.img
	dev=/dev/$(cat md)
	case ${fs} in
	msdosfs)
		atf_check -o ignore -e ignore newfs_msdos ${dev}
		;;
	ufs)
		atf_check -o ignore newfs ${dev}
		;;
	esac
}

# Mount $1 from ${dev}, with a snapshot if $2 is "snapshot", try every
# available file system on top of it, and check that unmounting it frees the
# device for another mount.
over_body()
{
	local first=$1 snapshot=$2 fs mode

	need_fs ${first}
	make_fs ${first}
	atf_check mkdir first second
	atf_check mount -t ${first} ${dev} first
	if [ "${snapshot}" = snapshot ]; then
		atf_check mksnap_ffs first/.snap/snap
	fi
	for fs in ${ALL_FS}; do
		load_fs ${fs} || continue
		for mode in ro rw; do
			atf_check -s not-exit:0 -e match:"Device busy" \
			    mount -t ${fs} -o ${mode} ${dev} second
		done
	done
	atf_check umount first
	atf_check mount -t ${first} ${dev} first
	atf_check umount first
}

common_cleanup()
{
	umount -f second 2>/dev/null
	umount -f first 2>/dev/null
	if [ -s md ]; then
		mdconfig -d -o force -u $(cat md)
	fi
}

atf_test_case over_cd9660 cleanup
over_cd9660_head()
{
	atf_set "descr" "No other file system mounts from a cd9660 device"
	common_head makefs
}
over_cd9660_body()
{
	over_body cd9660
}
over_cd9660_cleanup()
{
	common_cleanup
}

atf_test_case over_ext2fs cleanup
over_ext2fs_head()
{
	atf_set "descr" "No other file system mounts from an ext2fs device"
	common_head mke2fs
}
over_ext2fs_body()
{
	over_body ext2fs
}
over_ext2fs_cleanup()
{
	common_cleanup
}

atf_test_case over_msdosfs cleanup
over_msdosfs_head()
{
	atf_set "descr" "No other file system mounts from an msdosfs device"
	common_head newfs_msdos
}
over_msdosfs_body()
{
	over_body msdosfs
}
over_msdosfs_cleanup()
{
	common_cleanup
}

atf_test_case over_udf cleanup
over_udf_head()
{
	atf_set "descr" "No other file system mounts from a udf device"
	common_head mkisofs
}
over_udf_body()
{
	over_body udf
}
over_udf_cleanup()
{
	common_cleanup
}

atf_test_case over_ufs cleanup
over_ufs_head()
{
	atf_set "descr" "No other file system mounts from a ufs device"
	common_head newfs
}
over_ufs_body()
{
	over_body ufs
}
over_ufs_cleanup()
{
	common_cleanup
}

atf_test_case over_ufs_snapshot cleanup
over_ufs_snapshot_head()
{
	atf_set "descr" \
	    "No other file system mounts from a ufs device with a snapshot"
	common_head "newfs mksnap_ffs"
}
over_ufs_snapshot_body()
{
	over_body ufs snapshot
}
over_ufs_snapshot_cleanup()
{
	common_cleanup
}

atf_test_case failed_mount cleanup
failed_mount_head()
{
	atf_set "descr" "A failed mount leaves the device free"
	common_head newfs
}
failed_mount_body()
{
	local fs

	need_fs ufs
	make_fs none
	atf_check mkdir first
	for fs in cd9660 ext2fs msdosfs udf; do
		load_fs ${fs} || continue
		atf_check -s not-exit:0 -e match:"Invalid argument" \
		    mount -t ${fs} ${dev} first
	done
	atf_check -o ignore newfs ${dev}
	atf_check mount -t ufs ${dev} first
	atf_check umount first
	# Without force this fails if a mount left the device open.
	atf_check mdconfig -d -u $(cat md)
	rm md
}
failed_mount_cleanup()
{
	common_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case over_cd9660
	atf_add_test_case over_ext2fs
	atf_add_test_case over_msdosfs
	atf_add_test_case over_udf
	atf_add_test_case over_ufs
	atf_add_test_case over_ufs_snapshot
	atf_add_test_case failed_mount
}

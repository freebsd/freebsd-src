#
# Copyright (c) 2026 Rubicon Communications, LLC (Netgate)
#
# SPDX-License-Identifier: BSD-2-Clause
#
# A mount update between read-only and read-write changes the access
# counts of the file system's GEOM consumer.  Once the device is gone,
# g_vfs may already have dropped those counts and detached the consumer;
# the update must then neither panic ("access but not attached" on an
# INVARIANTS kernel) nor leave the file system unable to unmount.
#

common_head()
{
	atf_set "require.user" "root"
	atf_set "require.progs" "mdconfig $1"
}

# Load the module of file system type $1 if the kernel lacks it.
need_fs()
{
	kldstat -q -m $1 || kldload -n $1 ||
	    atf_skip "file system $1 is not available"
}

# Create a swap-backed memory disk ${dev} of size $1.
md_create()
{
	atf_check -o save:md mdconfig -a -t swap -s $1
	dev=/dev/$(cat md)
}

# Destroy ${dev} under the mount.  mdconfig(8) returns only once GEOM has
# destroyed the device, which it does after every consumer, that of the
# file system included, has detached.
destroy_dev()
{
	atf_check mdconfig -d -o force -u $(cat md)
	rm md
}

# Unmount mnt, forcibly if the plain unmount fails to write back.  Name it
# as the mount table does, so that umount(8) does not look it up on the
# file system without a device.
unmount_gone()
{
	local mnt

	mnt=$(realpath .)/mnt
	umount ${mnt} 2>/dev/null || atf_check umount -f ${mnt}
	if mount -p | awk -v m="${mnt}" '$2 == m { f = 1 } END { exit !f }'
	then
		atf_fail "${mnt} is still mounted"
	fi
}

# Create a FAT12 file system on ${dev}.  A swap-backed disk has no
# geometry, and newfs_msdos(8) warns about that unless it is given one.
newfs_fat12()
{
	atf_check -o ignore newfs_msdos -F 12 -h 16 -u 63 ${dev}
}

# Check that mnt is mounted with option $1, ro or rw.
check_mode()
{
	local mnt opts

	mnt=$(realpath mnt)
	opts=$(mount -p | awk -v m="${mnt}" '$2 == m { print $4 }')
	case ",${opts}," in
	*,$1,*)	;;
	*)	atf_fail "${mnt} is mounted '${opts}', not $1" ;;
	esac
}

common_cleanup()
{
	umount -f $(realpath .)/mnt 2>/dev/null
	if [ -s md ]; then
		mdconfig -d -o force -u $(cat md)
	fi
}

atf_test_case ext2fs_downgrade cleanup
ext2fs_downgrade_head()
{
	atf_set "descr" "ext2fs survives rw->ro once its device is gone"
	common_head mke2fs
}
ext2fs_downgrade_body()
{
	need_fs ext2fs
	md_create 16m
	atf_check -o ignore -e ignore mke2fs -q -F -t ext2 ${dev}
	atf_check mkdir mnt
	atf_check mount -t ext2fs ${dev} mnt
	# The update syncs first and gives up if that fails.  With the
	# superblock written already, it gets as far as dropping the write
	# access.
	atf_check sync
	destroy_dev
	# After dropping the write access ext2fs looks up the device name
	# again, which fails now that the node is gone.
	atf_check -s not-exit:0 -e ignore mount -u -o ro $(realpath mnt)
	unmount_gone
}
ext2fs_downgrade_cleanup()
{
	common_cleanup
}

atf_test_case ext2fs_upgrade cleanup
ext2fs_upgrade_head()
{
	atf_set "descr" "ext2fs refuses ro->rw once its device is gone"
	common_head mke2fs
}
ext2fs_upgrade_body()
{
	need_fs ext2fs
	md_create 16m
	atf_check -o ignore -e ignore mke2fs -q -F -t ext2 ${dev}
	atf_check mkdir mnt
	atf_check mount -t ext2fs -o ro ${dev} mnt
	destroy_dev
	atf_check -s not-exit:0 -e match:"Device not configured" \
	    mount -u -o rw $(realpath mnt)
	unmount_gone
}
ext2fs_upgrade_cleanup()
{
	common_cleanup
}

atf_test_case msdosfs_downgrade cleanup
msdosfs_downgrade_head()
{
	atf_set "descr" "msdosfs refuses rw->ro once its device is gone"
	common_head newfs_msdos
}
msdosfs_downgrade_body()
{
	need_fs msdosfs
	md_create 4m
	newfs_fat12
	atf_check mkdir mnt
	atf_check mount -t msdosfs ${dev} mnt
	destroy_dev
	# msdosfs looks up the device name first, which fails now that the
	# node is gone, and nothing changes.
	atf_check -s not-exit:0 -e ignore mount -u -o ro $(realpath mnt)
	check_mode rw
	unmount_gone
}
msdosfs_downgrade_cleanup()
{
	common_cleanup
}

atf_test_case msdosfs_upgrade cleanup
msdosfs_upgrade_head()
{
	atf_set "descr" "msdosfs refuses ro->rw once its device is gone"
	common_head newfs_msdos
}
msdosfs_upgrade_body()
{
	need_fs msdosfs
	md_create 4m
	newfs_fat12
	atf_check mkdir mnt
	atf_check mount -t msdosfs -o ro ${dev} mnt
	destroy_dev
	atf_check -s not-exit:0 -e ignore mount -u -o rw $(realpath mnt)
	check_mode ro
	unmount_gone
}
msdosfs_upgrade_cleanup()
{
	common_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case ext2fs_downgrade
	atf_add_test_case ext2fs_upgrade
	atf_add_test_case msdosfs_downgrade
	atf_add_test_case msdosfs_upgrade
}

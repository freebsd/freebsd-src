#
# Copyright (c) 2026 Rubicon Communications, LLC (Netgate)
#
# SPDX-License-Identifier: BSD-2-Clause
#
# A mounted file system must survive its device going away.  devfs then
# reclaims the vnode of the device, so a file system that does its I/O
# through that vnode, rather than through a private mntfs vnode, trips
# the vnode lock assertion in getblkx() on an INVARIANTS kernel.
#
# Each test makes one access through the device vnode after the device is
# gone.  It may fail, or be served from the cache; it must not panic, and
# the file system must still unmount.
#

common_head()
{
	atf_set "require.user" "root"
	atf_set "require.progs" "mdconfig $1"
}

# Attach image $1 as ${dev} and mount it as type $2 on mnt, loading the
# module of $2 if the kernel lacks it.
attach_mount()
{
	kldstat -q -m $2 || kldload -n $2 ||
	    atf_skip "file system $2 is not available"
	atf_check -o save:md mdconfig -a -t vnode -f "$1"
	dev=/dev/$(cat md)
	atf_check mkdir mnt
	atf_check mount -t $2 ${dev} mnt
}

# Destroy ${dev} under the mount.  mdconfig(8) returns only once GEOM has
# destroyed the device; devfs then drops the node, and reclaims its vnode,
# at the next lookup in /dev.
destroy_dev()
{
	atf_check mdconfig -d -o force -u $(cat md)
	rm md
	ls /dev > /dev/null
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

common_cleanup()
{
	umount -f $(realpath .)/mnt 2>/dev/null
	if [ -s md ]; then
		mdconfig -d -o force -u $(cat md)
	fi
}

atf_test_case cd9660_readlink cleanup
cd9660_readlink_head()
{
	atf_set "descr" "cd9660 reads a Rock Ridge symlink after its device is gone"
	common_head makefs
}
cd9660_readlink_body()
{
	atf_check mkdir iso
	echo x > iso/target
	atf_check ln -s target iso/link
	atf_check makefs -t cd9660 -o rockridge fs.img iso
	attach_mount fs.img cd9660
	atf_check test -L mnt/link
	destroy_dev
	# cd9660_readlink() reads the directory record through the device.
	atf_check -s ignore -o ignore -e ignore readlink mnt/link
	unmount_gone
}
cd9660_readlink_cleanup()
{
	common_cleanup
}

atf_test_case ext2fs_unmount cleanup
ext2fs_unmount_head()
{
	atf_set "descr" "ext2fs unmounts after its device is gone"
	common_head mke2fs
}
ext2fs_unmount_body()
{
	atf_check truncate -s 64m fs.img
	atf_check -o ignore -e ignore mke2fs -q -F -t ext2 fs.img
	attach_mount fs.img ext2fs
	echo x > mnt/file
	atf_check sync
	destroy_dev
	# The unmount writes the superblock through the device.
	unmount_gone
}
ext2fs_unmount_cleanup()
{
	common_cleanup
}

atf_test_case udf_lookup cleanup
udf_lookup_head()
{
	atf_set "descr" "udf looks up a file after its device is gone"
	common_head mkisofs
}
udf_lookup_body()
{
	local i

	atf_check mkdir -p udf/dir
	for i in $(jot 64); do
		echo ${i} > udf/dir/file${i}
	done
	atf_check -o ignore -e ignore mkisofs -udf -o fs.img udf
	attach_mount fs.img udf
	atf_check -o ignore ls mnt/dir
	destroy_dev
	# Reading the file entries goes through the device vnode.
	atf_check -s ignore -o ignore -e ignore ls -l mnt/dir
	unmount_gone
}
udf_lookup_cleanup()
{
	common_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case cd9660_readlink
	atf_add_test_case ext2fs_unmount
	atf_add_test_case udf_lookup
}

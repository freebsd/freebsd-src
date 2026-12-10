#
# Copyright (c) 2026 The FreeBSD Foundation
#
# This software was developed by Konstantin Belousov <kib@FreeBSD.org>
# under sponsorship from the FreeBSD Foundation.
#
# SPDX-License-Identifier: BSD-2-Clause
#

# Create a FAT file system on a memory disk and mount it rw on mnt.
msdosfs_mkfs()
{
	atf_check -o save:md_unit mdconfig -a -t swap -s 4m
	atf_check -o ignore newfs_msdos -F 12 -h 16 -u 63 \
	    /dev/$(cat md_unit)
	atf_check mkdir mnt
	atf_check mount -t msdosfs /dev/$(cat md_unit) mnt
}

msdosfs_cleanup()
{
	umount -f mnt 2>/dev/null || true
	if [ -f md_unit ]; then
		mdconfig -d -u $(cat md_unit) || true
	fi
}

atf_test_case fsync_root cleanup
fsync_root_head()
{
	atf_set "descr" "fsync(2) of the root directory"
	atf_set "require.user" "root"
}
fsync_root_body()
{
	msdosfs_mkfs
	atf_check fsync mnt
}
fsync_root_cleanup()
{
	msdosfs_cleanup
}

atf_test_case remount_ro cleanup
remount_ro_head()
{
	atf_set "descr" "rw->ro remount keeps the data written before it"
	atf_set "require.user" "root"
}
remount_ro_body()
{
	msdosfs_mkfs
	atf_check -o save:mnt/file echo foo
	atf_check mount -u -o ro mnt
	atf_check -s not-exit:0 -e ignore touch mnt/file2
	# Mount again, so that the file size comes from the directory
	# entry on disk.
	atf_check umount mnt
	atf_check mount -t msdosfs -o ro /dev/$(cat md_unit) mnt
	atf_check -o inline:"foo\n" cat mnt/file
}
remount_ro_cleanup()
{
	msdosfs_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case fsync_root
	atf_add_test_case remount_ro
}

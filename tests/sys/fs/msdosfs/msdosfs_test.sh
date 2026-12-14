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

# Check that the mount on mnt is $1, ro or rw.
msdosfs_check_rorw()
{
	local o

	o=$(mount -p | awk -v m="$(realpath mnt)" \
	    '$2 == m { split($4, o, ","); print o[1] }')
	[ "${o}" = "$1" ] || atf_fail "mnt is mounted '${o}', not $1"
}

# Check that the memory disk has GEOM access mode $1, such as r1w0e0.
md_check_mode()
{
	local m

	m=$(geom md list $(cat md_unit) | awk '$1 == "Mode:" { print $2 }')
	[ "${m}" = "$1" ] || atf_fail "$(cat md_unit) has mode ${m}, not $1"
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

atf_test_case update_ro_failed cleanup
update_ro_failed_head()
{
	atf_set "descr" "a failed rw->ro update leaves the mount rw"
	atf_set "require.user" "root"
}
update_ro_failed_body()
{
	msdosfs_mkfs
	# The device name does not resolve, so the update fails.
	atf_check -s not-exit:0 -e ignore mount -u -t msdosfs -o ro \
	    $(realpath .)/nonexistent $(realpath mnt)
	msdosfs_check_rorw rw
	# Allocate clusters, which a read-only msdosfs refuses to do.
	atf_check -o ignore -e ignore dd if=/dev/zero of=mnt/file bs=64k \
	    count=4
	atf_check umount mnt
}
update_ro_failed_cleanup()
{
	msdosfs_cleanup
}

atf_test_case update_rw_failed cleanup
update_rw_failed_head()
{
	atf_set "descr" "a failed ro->rw update leaves the mount ro"
	atf_set "require.user" "root"
}
update_rw_failed_body()
{
	msdosfs_mkfs
	atf_check umount mnt
	atf_check mount -t msdosfs -o ro /dev/$(cat md_unit) mnt
	# The device name does not resolve, so the update fails.
	atf_check -s not-exit:0 -e ignore mount -u -t msdosfs -o rw \
	    $(realpath .)/nonexistent $(realpath mnt)
	msdosfs_check_rorw ro
	# The file system must not keep the device open for writing.
	md_check_mode r1w0e0
	atf_check umount mnt
}
update_rw_failed_cleanup()
{
	msdosfs_cleanup
}

atf_test_case unlinked_nlink cleanup
unlinked_nlink_head()
{
	atf_set "descr" "an open file has no links after unlink(2)"
	atf_set "require.user" "root"
}
unlinked_nlink_body()
{
	msdosfs_mkfs
	atf_check touch mnt/file
	exec 5< mnt/file
	atf_check -o inline:"1\n" stat -f %l <&5
	atf_check rm mnt/file
	atf_check -o inline:"0\n" stat -f %l <&5
	exec 5<&-
}
unlinked_nlink_cleanup()
{
	msdosfs_cleanup
}

remount_ro_unlinked_head()
{
	atf_set "descr" "rw->ro remount fails while an unlinked file is open"
	atf_set "require.user" "root"
}
remount_ro_unlinked_body()
{
	msdosfs_mkfs
	atf_check -o save:mnt/file echo foo
	exec 3<mnt/file
	atf_check rm mnt/file
	# The clusters of an unlinked file are freed on its last close,
	# which a read-only mount cannot do.
	atf_check -s exit:1 -e match:"Device busy" mount -u -o ro $(pwd)/mnt
	exec 3<&-
	atf_check mount -u -o ro $(pwd)/mnt
	atf_check umount mnt
	atf_check -o ignore fsck_msdosfs -n /dev/$(cat md_unit)
}
remount_ro_unlinked_cleanup()
{
	msdosfs_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case fsync_root
	atf_add_test_case remount_ro
	atf_add_test_case update_ro_failed
	atf_add_test_case update_rw_failed
	atf_add_test_case unlinked_nlink
	atf_add_test_case remount_ro_unlinked
}

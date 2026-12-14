#
# Copyright (c) 2026 Rubicon Communications, LLC (Netgate)
#
# SPDX-License-Identifier: BSD-2-Clause
#

common_head()
{
	atf_set "require.user" "root"
	atf_set "require.progs" "mdconfig mke2fs $1"
}

# Create an ext2 file system on a memory disk and mount it on mnt, with
# mount options $1.
ext2fs_mkfs()
{
	kldstat -q -m ext2fs || kldload -n ext2fs ||
	    atf_skip "ext2fs is not available"
	atf_check -o save:md_unit mdconfig -a -t swap -s 16m
	atf_check -o ignore -e ignore mke2fs -q -F -t ext2 /dev/$(cat md_unit)
	atf_check mkdir mnt
	atf_check mount -t ext2fs -o $1 /dev/$(cat md_unit) mnt
}

# Check that the mount on mnt is $1, ro or rw.
ext2fs_check_rorw()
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

ext2fs_cleanup()
{
	umount -f mnt 2>/dev/null || true
	if [ -f md_unit ]; then
		mdconfig -d -u $(cat md_unit) || true
	fi
}

atf_test_case update_ro_failed cleanup
update_ro_failed_head()
{
	atf_set "descr" "a failed rw->ro update leaves the mount rw"
	common_head
}
update_ro_failed_body()
{
	ext2fs_mkfs rw
	# The device name does not resolve, so the update fails.
	atf_check -s not-exit:0 -e ignore mount -u -t ext2fs -o ro \
	    $(realpath .)/nonexistent $(realpath mnt)
	ext2fs_check_rorw rw
	md_check_mode r1w1e1
	atf_check -o ignore -e ignore dd if=/dev/zero of=mnt/file bs=64k \
	    count=4
	atf_check sync
	atf_check umount mnt
}
update_ro_failed_cleanup()
{
	ext2fs_cleanup
}

atf_test_case update_ro_busy cleanup
update_ro_busy_head()
{
	atf_set "descr" "a rw->ro update refused as busy leaves the mount rw"
	common_head
}
update_ro_busy_body()
{
	ext2fs_mkfs rw
	# A file open for writing makes the update fail.
	exec 3>mnt/file
	atf_check -s not-exit:0 -e match:"Device busy" \
	    mount -u -o ro $(realpath mnt)
	ext2fs_check_rorw rw
	md_check_mode r1w1e1
	atf_check -o ignore -e ignore \
	    sh -c 'dd if=/dev/zero bs=64k count=4 >&3'
	exec 3>&-
	atf_check sync
	atf_check mount -u -o ro $(realpath mnt)
	ext2fs_check_rorw ro
	atf_check umount mnt
}
update_ro_busy_cleanup()
{
	ext2fs_cleanup
}

atf_test_case update_rw_failed cleanup
update_rw_failed_head()
{
	atf_set "descr" "a failed ro->rw update leaves the mount ro"
	common_head
}
update_rw_failed_body()
{
	ext2fs_mkfs ro
	# The device name does not resolve, so the update fails.
	atf_check -s not-exit:0 -e ignore mount -u -t ext2fs -o rw \
	    $(realpath .)/nonexistent $(realpath mnt)
	ext2fs_check_rorw ro
	# The file system must not keep the device open for writing.
	md_check_mode r1w0e0
	atf_check umount mnt
}
update_rw_failed_cleanup()
{
	ext2fs_cleanup
}

atf_test_case update_rw_unclean cleanup
update_rw_unclean_head()
{
	atf_set "descr" "a ro->rw update refused as unclean leaves the mount ro"
	common_head debugfs
}
update_rw_unclean_body()
{
	ext2fs_mkfs rw
	atf_check umount mnt
	# Clear the clean bit, as a crash would.
	atf_check -o ignore -e ignore debugfs -w -R "ssv state 0" \
	    /dev/$(cat md_unit)
	atf_check mount -t ext2fs -o ro /dev/$(cat md_unit) mnt
	atf_check -s not-exit:0 -e match:"Operation not permitted" \
	    mount -u -o rw $(realpath mnt)
	ext2fs_check_rorw ro
	md_check_mode r1w0e0
	atf_check umount mnt
}
update_rw_unclean_cleanup()
{
	ext2fs_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case update_ro_failed
	atf_add_test_case update_ro_busy
	atf_add_test_case update_rw_failed
	atf_add_test_case update_rw_unclean
}

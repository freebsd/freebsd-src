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

img_u8()
{
	od -An -tu1 -j $1 -N1 img | tr -d ' '
}

# Read the 16-bit little-endian value at offset $1 of img.
img_u16()
{
	set -- $(od -An -tu1 -j $1 -N2 img)
	echo $(($1 + ($2 << 8)))
}

# Write the 16-bit little-endian value $2 at offset $1 of img.
img_w16()
{
	printf "\\$(printf %o $(($2 & 255)))\\$(printf %o $(($2 >> 8)))" |
	    dd of=img bs=1 seek=$1 conv=notrunc status=none
}

# Mark the first cluster of the file with the 8.3 name $1 in the root
# directory free in each FAT of the FAT12 file system on ${dev}.
fat12_free()
{
	local bps c i nfat nroot o rsvd root spf w

	atf_check dd if=${dev} of=img bs=64k status=none
	bps=$(img_u16 11)
	rsvd=$(img_u16 14)
	nfat=$(img_u8 16)
	nroot=$(img_u16 17)
	spf=$(img_u16 22)
	root=$(((rsvd + nfat * spf) * bps))
	c=
	for i in $(jot ${nroot} 0); do
		if [ "$(dd if=img bs=1 skip=$((root + i * 32)) count=11 \
		    status=none)" = "$1" ]; then
			c=$(img_u16 $((root + i * 32 + 26)))
			break
		fi
	done
	[ -n "${c}" ] || atf_fail "no '$1' in the root directory"
	for i in $(jot ${nfat} 0); do
		# Two FAT12 entries share three bytes.
		o=$(((rsvd + i * spf) * bps + c + c / 2))
		w=$(img_u16 ${o})
		if [ $((c % 2)) -eq 0 ]; then
			img_w16 ${o} $((w & 0xf000))
		else
			img_w16 ${o} $((w & 0x000f))
		fi
	done
	atf_check dd if=img of=${dev} bs=64k status=none
	rm img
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

atf_test_case msdosfs_error_ro cleanup
msdosfs_error_ro_head()
{
	atf_set "descr" "msdosfs error remount works once its device is gone"
	common_head "newfs_msdos od"
}
msdosfs_error_ro_body()
{
	local i mnt

	need_fs msdosfs
	md_create 4m
	newfs_fat12
	atf_check mkdir mnt
	atf_check mount -t msdosfs ${dev} mnt
	atf_check -x "echo hi > mnt/f"
	atf_check umount mnt
	# Removing f then frees a cluster that the FAT says is free already.
	# msdosfs takes that for corruption and remounts read-only, which
	# drops its write access without looking the device up.
	fat12_free "F          "
	# With async the removal only dirties the directory buffer; otherwise
	# rm would fail with ENXIO.
	atf_check mount -t msdosfs -o async ${dev} mnt
	# Read the root directory while the device is still there.
	atf_check -o inline:"hi\n" cat mnt/f
	# The remount runs from a task, and fails if the vnode under the mount
	# is locked.  A lookup of mnt can lock it, so do none while waiting.
	mnt=$(realpath mnt)
	destroy_dev
	atf_check rm mnt/f
	for i in $(jot 50); do
		mount -p | awk -v m="${mnt}" '$2 == m &&
		    $4 ~ /(^|,)ro(,|$)/ { f = 1 } END { exit !f }' && break
		sleep 0.1
	done
	check_mode ro
	unmount_gone
}
msdosfs_error_ro_cleanup()
{
	common_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case ext2fs_downgrade
	atf_add_test_case ext2fs_upgrade
	atf_add_test_case msdosfs_downgrade
	atf_add_test_case msdosfs_error_ro
	atf_add_test_case msdosfs_upgrade
}

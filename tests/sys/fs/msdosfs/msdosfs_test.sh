#
# Copyright (c) 2026 The FreeBSD Foundation
#
# This software was developed by Konstantin Belousov <kib@FreeBSD.org>
# under sponsorship from the FreeBSD Foundation.
#
# SPDX-License-Identifier: BSD-2-Clause
#

# Create a FAT file system on a memory disk and mount it rw on mnt.
# The optional arguments are the disk size and newfs_msdos options.
msdosfs_mkfs()
{
	atf_check -o save:md_unit mdconfig -a -t swap -s ${1:-4m}
	atf_check -o ignore newfs_msdos ${2:--F 12} -h 16 -u 63 \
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

# Print the little-endian integer of $3 bytes at the offset $2 in the
# file $1.
getle()
{
	od -A n -t u1 -j $2 -N $3 $1 |
	    awk '{ for (i = NF; i > 0; i--) v = v * 256 + $i; print v }'
}

# Create FILE on the FAT16 file system on the device $1 mounted on $2,
# and mark its cluster free in all FATs behind the mount.  Then freeing
# the cluster on rm of FILE is an integrity error.
msdosfs_bad_file()
{
	atf_check -o save:$2/FILE echo foo
	atf_check umount $2

	# FILE is the first root directory entry.
	atf_check -e ignore dd if=$1 of=img bs=1m
	bps=$(getle img 11 2)
	res=$(getle img 14 2)
	nfats=$(getle img 16 1)
	fatsz=$(getle img 22 2)
	cl=$(getle img $(((res + nfats * fatsz) * bps + 26)) 2)
	i=0
	while [ $i -lt $nfats ]; do
		atf_check -e ignore dd if=/dev/zero of=img bs=1 count=2 \
		    seek=$(((res + i * fatsz) * bps + cl * 2)) conv=notrunc
		i=$((i + 1))
	done
	atf_check -e ignore dd if=img of=$1 bs=1m
	atf_check mount -t msdosfs $1 $2
}

# Break the ".." entry of DIR, the first root directory entry of the
# unmounted FAT12/16 file system on the device $1, so that fsck_msdosfs -y
# removes DIR and frees its cluster.
msdosfs_bad_dotdot()
{
	atf_check -e ignore dd if=$1 of=img bs=1m
	bps=$(getle img 11 2)
	spc=$(getle img 13 1)
	res=$(getle img 14 2)
	nfats=$(getle img 16 1)
	rootents=$(getle img 17 2)
	fatsz=$(getle img 22 2)
	root=$(((res + nfats * fatsz) * bps))
	cl=$(getle img $((root + 26)) 2)
	# ".." is the second entry of the cluster.
	off=$((root + rootents * 32 + (cl - 2) * spc * bps + 32))
	printf XX >ent
	atf_check -e ignore dd if=ent of=img bs=1 seek=$off conv=notrunc
	atf_check -e ignore dd if=img of=$1 bs=1m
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
	atf_check mount -u -o ro $(pwd)/mnt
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

atf_test_case remount_ro_unlinked cleanup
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

atf_test_case integrity_error cleanup
integrity_error_head()
{
	atf_set "descr" "Integrity error remount leaves the volume dirty"
	atf_set "require.user" "root"
}
integrity_error_body()
{
	# FAT12 has no dirty flag.
	msdosfs_mkfs 4m "-F 16 -c 1"
	msdosfs_bad_file /dev/$(cat md_unit) mnt

	# The integrity error remounts the volume read-only from a task.
	atf_check rm mnt/FILE
	i=0
	while ! mount | grep -q "^/dev/$(cat md_unit) on .*read-only"; do
		[ $i -lt 100 ] || atf_fail "Not remounted read-only"
		i=$((i + 1))
		sleep 0.1
	done
	atf_check umount mnt
	atf_check -o match:"MARKING FILE SYSTEM CLEAN" \
	    fsck_msdosfs -p /dev/$(cat md_unit)
}
integrity_error_cleanup()
{
	msdosfs_cleanup
}

atf_test_case unmount_unlinked cleanup
unmount_unlinked_head()
{
	atf_set "descr" "umount -f with an open unlinked file updates FSInfo"
	atf_set "require.user" "root"
}
unmount_unlinked_body()
{
	# Only FAT32 has FSInfo.
	msdosfs_mkfs 64m "-F 32 -c 1"
	atf_check -e ignore dd if=/dev/zero of=mnt/file bs=64k count=1
	exec 3<mnt/file
	atf_check rm mnt/file
	# The forced unmount frees the clusters of the file after the sync
	# done by the suspension.
	atf_check umount -f mnt
	exec 3<&-
	atf_check -o not-match:"FSInfo" fsck_msdosfs -n /dev/$(cat md_unit)
}
unmount_unlinked_cleanup()
{
	msdosfs_cleanup
}

atf_test_case integrity_error_unmount cleanup
integrity_error_unmount_head()
{
	atf_set "descr" "Unmount racing the integrity error remount"
	atf_set "require.user" "root"
}
integrity_error_unmount_body()
{
	if ! kldstat -q -m g_nop; then
		geom nop load || atf_skip "could not load module for geom nop"
	fi

	msdosfs_mkfs 4m "-F 16 -c 1"
	msdosfs_bad_file /dev/$(cat md_unit) mnt

	atf_check -o save:md_slow mdconfig -a -t swap -s 4m
	atf_check gnop create $(cat md_slow)
	atf_check -o ignore newfs_msdos -F 16 -c 1 -h 16 -u 63 \
	    /dev/$(cat md_slow).nop
	atf_check mkdir slow
	atf_check mount -t msdosfs /dev/$(cat md_slow).nop slow
	msdosfs_bad_file /dev/$(cat md_slow).nop slow

	# The remount task of slow waits for its writes, delayed by gnop,
	# and keeps the remount task of mnt queued on taskqueue_thread
	# until the unmount of mnt waits for it.
	atf_check gnop configure -d 1000 -x 100 $(cat md_slow).nop
	atf_check rm slow/FILE
	atf_check rm mnt/FILE
	atf_check umount mnt
	# The unmount must not mark the volume clean.
	atf_check -o match:"MARKING FILE SYSTEM CLEAN" \
	    fsck_msdosfs -p /dev/$(cat md_unit)
}
integrity_error_unmount_cleanup()
{
	umount -f slow 2>/dev/null || true
	if [ -f md_slow ]; then
		gnop destroy -f $(cat md_slow).nop 2>/dev/null || true
		mdconfig -d -u $(cat md_slow) || true
	fi
	msdosfs_cleanup
}

atf_test_case bad_cluster_link cleanup
bad_cluster_link_head()
{
	atf_set "descr" "Out-of-range cluster links are integrity errors"
	atf_set "require.user" "root"
}
bad_cluster_link_body()
{
	msdosfs_mkfs 4m "-F 16 -c 1"
	atf_check -e ignore dd if=/dev/random of=mnt/FILE bs=1k count=1
	atf_check umount mnt
	atf_check -e ignore dd if=/dev/$(cat md_unit) of=img bs=1m

	# Link the first cluster of FILE, the first root directory entry,
	# to the cluster 0, which maps to the end of the root directory,
	# and to a cluster past the end.
	bps=$(getle img 11 2)
	res=$(getle img 14 2)
	nfats=$(getle img 16 1)
	fatsz=$(getle img 22 2)
	cl=$(getle img $(((res + nfats * fatsz) * bps + 26)) 2)
	for link in '\000\000' '\365\377'; do
		printf "$link" >ent
		i=0
		while [ $i -lt $nfats ]; do
			atf_check -e ignore dd if=ent of=img bs=1 \
			    seek=$(((res + i * fatsz) * bps + cl * 2)) \
			    conv=notrunc
			i=$((i + 1))
		done
		atf_check -e ignore dd if=img of=/dev/$(cat md_unit) bs=1m
		atf_check mount -t msdosfs /dev/$(cat md_unit) mnt
		atf_check -s not-exit:0 -o ignore \
		    -e match:"Integrity check failed" cat mnt/FILE
		i=0
		while ! mount |
		    grep -q "^/dev/$(cat md_unit) on .*read-only"; do
			[ $i -lt 100 ] || atf_fail "Not remounted read-only"
			i=$((i + 1))
			sleep 0.1
		done
		atf_check umount mnt
	done
}
bad_cluster_link_cleanup()
{
	msdosfs_cleanup
}

atf_test_case fat12_1k_sectors cleanup
fat12_1k_sectors_head()
{
	atf_set "descr" "FAT12 cluster bitmap with 1024 byte sectors"
	atf_set "require.user" "root"
}
fat12_1k_sectors_body()
{
	# The second FAT block starts at the offset 2048, where no FAT12
	# entry starts.  file1 takes the clusters of the first block, and
	# file2 the clusters of the second one.
	msdosfs_mkfs 3m "-F 12 -S 1024 -c 1"
	atf_check -e ignore dd if=/dev/zero of=mnt/file1 bs=1k count=1364
	atf_check -e ignore dd if=/dev/zero of=mnt/file2 bs=1k count=1365
	atf_check rm mnt/file1
	atf_check -o save:df df -k mnt
	# The mount builds the cluster bitmap from the FAT.
	atf_check umount mnt
	atf_check mount -t msdosfs /dev/$(cat md_unit) mnt
	atf_check -o file:df df -k mnt
	atf_check rm mnt/file2
	atf_check umount mnt
	atf_check -o ignore fsck_msdosfs -n /dev/$(cat md_unit)
}
fat12_1k_sectors_cleanup()
{
	msdosfs_cleanup
}

atf_test_case fat12_last_entry cleanup
fat12_last_entry_head()
{
	atf_set "descr" "Cluster of the last FAT12 entry is used"
	atf_set "require.user" "root"
}
fat12_last_entry_body()
{
	# The one sector FAT holds 341 FAT12 entries, the last one at the
	# offset 510, for the 339 clusters.
	msdosfs_mkfs 1m "-F 12 -c 1 -s 374"
	atf_check -s exit:1 -e match:"No space left on device" \
	    dd if=/dev/zero of=mnt/file bs=512 count=340
	atf_check -o inline:"$((339 * 512))\n" stat -f %z mnt/file
	atf_check umount mnt
	atf_check -o match:"free \(0 clusters\)" \
	    fsck_msdosfs -n /dev/$(cat md_unit)
}
fat12_last_entry_cleanup()
{
	msdosfs_cleanup
}

atf_test_case rename_short_target cleanup
rename_short_target_head()
{
	atf_set "descr" "Rename over a short-name-only target"
	atf_set "require.user" "root"
}
rename_short_target_body()
{
	msdosfs_mkfs
	atf_check mkdir mnt/dir
	# Upper case 8.3 names get no long name entries.  The long name
	# entry of b.txt must not overwrite A.TXT, which precedes B.TXT.
	atf_check -o save:mnt/dir/A.TXT echo a
	atf_check -o save:mnt/dir/B.TXT echo b
	atf_check -o save:mnt/dir/src echo src
	atf_check mv mnt/dir/src mnt/dir/b.txt
	atf_check umount mnt
	atf_check mount -t msdosfs /dev/$(cat md_unit) mnt
	atf_check -o inline:"A.TXT\nb.txt\n" ls mnt/dir
	atf_check -o inline:"a\n" cat mnt/dir/A.TXT
	atf_check -o inline:"src\n" cat mnt/dir/b.txt
	atf_check umount mnt
	atf_check -o ignore fsck_msdosfs -n /dev/$(cat md_unit)
}
rename_short_target_cleanup()
{
	msdosfs_cleanup
}

atf_test_case rename_short_target_root cleanup
rename_short_target_root_head()
{
	atf_set "descr" "Rename over a short-name-only target in root slot 0"
	atf_set "require.user" "root"
}
rename_short_target_root_body()
{
	msdosfs_mkfs
	# B.TXT takes the first root directory slot, so there is no slot
	# before it for the long name entry of b.txt.
	atf_check -o save:mnt/B.TXT echo b
	atf_check -o save:mnt/src echo src
	atf_check mv mnt/src mnt/b.txt
	atf_check umount mnt
	atf_check mount -t msdosfs /dev/$(cat md_unit) mnt
	atf_check -o inline:"b.txt\n" ls mnt
	atf_check -o inline:"src\n" cat mnt/b.txt
	atf_check umount mnt
	atf_check -o ignore fsck_msdosfs -n /dev/$(cat md_unit)
}
rename_short_target_root_cleanup()
{
	msdosfs_cleanup
}

atf_test_case stale_fh_unlink cleanup
stale_fh_unlink_head()
{
	atf_set "descr" "File handle of a removed file is stale"
	atf_set "require.user" "root"
}
stale_fh_unlink_body()
{
	msdosfs_mkfs
	atf_check -o save:mnt/file echo foo
	atf_check -o save:fh $(atf_get_srcdir)/msdosfs_helper getfh mnt/file
	atf_check -o ignore stat -H $(cat fh)
	atf_check rm mnt/file
	atf_check -s exit:1 -e match:"Stale NFS file handle" stat -H $(cat fh)
}
stale_fh_unlink_cleanup()
{
	msdosfs_cleanup
}

atf_test_case stale_fh_rmdir cleanup
stale_fh_rmdir_head()
{
	atf_set "descr" "File handle of a removed directory is stale"
	atf_set "require.user" "root"
}
stale_fh_rmdir_body()
{
	msdosfs_mkfs 1m "-F 12 -c 1"
	atf_check mkdir mnt/dir
	atf_check -o save:fh $(atf_get_srcdir)/msdosfs_helper getfh mnt/dir
	atf_check -o ignore stat -H $(cat fh)
	# Fill the volume, so that mkdir reuses the cluster of dir.  A
	# write that does not fit is undone, so write by cluster.
	atf_check -s exit:1 -e ignore dd if=/dev/zero of=mnt/file bs=512
	atf_check rmdir mnt/dir
	atf_check -s exit:1 -e match:"Stale NFS file handle" stat -H $(cat fh)
	# mkdir would pick up a denode instantiated by stat -H, with the
	# size of two clusters computed from the free FAT entry.
	atf_check mkdir mnt/dir
	atf_check -o inline:"512\n" stat -f %z mnt/dir
	atf_check rm mnt/file
	atf_check umount mnt
	atf_check -o ignore fsck_msdosfs -n /dev/$(cat md_unit)
}
stale_fh_rmdir_cleanup()
{
	msdosfs_cleanup
}

atf_test_case stale_fh_rename cleanup
stale_fh_rename_head()
{
	atf_set "descr" "File handle of a directory replaced by rename is stale"
	atf_set "require.user" "root"
}
stale_fh_rename_body()
{
	msdosfs_mkfs
	atf_check mkdir mnt/dir mnt/src
	atf_check -o save:fh $(atf_get_srcdir)/msdosfs_helper getfh mnt/dir
	atf_check -o ignore stat -H $(cat fh)
	atf_check $(atf_get_srcdir)/msdosfs_helper rename mnt/src mnt/dir
	atf_check -s exit:1 -e match:"Stale NFS file handle" stat -H $(cat fh)
	atf_check umount mnt
	atf_check -o ignore fsck_msdosfs -n /dev/$(cat md_unit)
}
stale_fh_rename_cleanup()
{
	msdosfs_cleanup
}

atf_test_case stale_fh_fsck cleanup
stale_fh_fsck_head()
{
	atf_set "descr" "File handles of a directory removed by fsck are stale"
	atf_set "require.user" "root"
}
stale_fh_fsck_body()
{
	msdosfs_mkfs
	atf_check mkdir mnt/DIR mnt/live
	atf_check -o save:mnt/DIR/FILE echo foo
	atf_check -o save:fh.dir \
	    $(atf_get_srcdir)/msdosfs_helper getfh mnt/DIR
	atf_check -o save:fh.file \
	    $(atf_get_srcdir)/msdosfs_helper getfh mnt/DIR/FILE
	atf_check -o save:fh.live \
	    $(atf_get_srcdir)/msdosfs_helper getfh mnt/live
	atf_check umount mnt
	msdosfs_bad_dotdot /dev/$(cat md_unit)
	atf_check -o match:"Remove\? yes" \
	    fsck_msdosfs -y /dev/$(cat md_unit)
	atf_check mount -t msdosfs /dev/$(cat md_unit) mnt
	# Handles are valid across the unmount.
	atf_check -o ignore stat -H $(cat fh.live)
	# The entries of FILE and DIR are still in the freed cluster.
	atf_check -s exit:1 -e match:"Stale NFS file handle" \
	    stat -H $(cat fh.file)
	atf_check -s exit:1 -e match:"Stale NFS file handle" \
	    stat -H $(cat fh.dir)
}
stale_fh_fsck_cleanup()
{
	msdosfs_cleanup
}

atf_test_case stale_fh_reuse cleanup
stale_fh_reuse_head()
{
	atf_set "descr" "File handle of a reused entry is stale"
	atf_set "require.user" "root"
}
stale_fh_reuse_body()
{
	msdosfs_mkfs
	# Keep FILE out of the first entry, which looks like a cluster start.
	atf_check touch mnt/A mnt/FILE
	atf_check -o save:fh $(atf_get_srcdir)/msdosfs_helper getfh mnt/FILE
	atf_check -o ignore stat -H $(cat fh)
	atf_check rm mnt/FILE
	# DIR takes the entry of FILE, but is located by its "." entry.
	atf_check mkdir mnt/DIR
	atf_check -s exit:1 -e match:"Stale NFS file handle" stat -H $(cat fh)
	atf_check rmdir mnt/DIR
	# The long name comes first, before the short name entry.
	atf_check touch mnt/longfilename
	atf_check -s exit:1 -e match:"Stale NFS file handle" stat -H $(cat fh)
}
stale_fh_reuse_cleanup()
{
	msdosfs_cleanup
}

atf_test_case bad_fh cleanup
bad_fh_head()
{
	atf_set "descr" "File handles with a malformed location are stale"
	atf_set "require.user" "root"
}
bad_fh_body()
{
	msdosfs_mkfs
	atf_check -o save:fh.root $(atf_get_srcdir)/msdosfs_helper getfh mnt
	atf_check -o ignore stat -H $(cat fh.root)
	atf_check mkdir mnt/dir
	# Upper case 8.3 names take one entry each.  With "." and "..", the
	# entry of F7 is at the offset 256.
	atf_check touch mnt/dir/F1 mnt/dir/F2 mnt/dir/F3 mnt/dir/F4 \
	    mnt/dir/F5 mnt/dir/F6 mnt/dir/F7
	atf_check -o save:fh $(atf_get_srcdir)/msdosfs_helper getfh mnt/dir/F7
	atf_check -o ignore stat -H $(cat fh)

	# The digits 25-32 are the cluster and 33-40 the offset of the
	# directory entry.  The new values are the same in both byte orders.
	head=$(cut -c 1-24 fh)
	cl=$(cut -c 25-32 fh)
	tail=$(cut -c 41- fh)
	# In turn: not aligned, not aligned at the cluster end, F7 plus 64K,
	# no such cluster, and two past the end of the root directory.  A
	# kernel that does not check the offset accepts the first one, and
	# can panic on the others.
	for loc in ${cl}01000001 ${cl}ffffffff ${cl}00010100 \
	    ffffffff00000000 0000000001000001 0000000000010100; do
		atf_check -s exit:1 -e match:"Stale NFS file handle" \
		    stat -H ${head}${loc}${tail}
	done
}
bad_fh_cleanup()
{
	msdosfs_cleanup
}

atf_test_case root_fh_fat32 cleanup
root_fh_fat32_head()
{
	atf_set "descr" "File handle of the FAT32 root directory"
	atf_set "require.user" "root"
}
root_fh_fat32_body()
{
	msdosfs_mkfs 64m "-F 32 -c 1"
	atf_check -o save:fh $(atf_get_srcdir)/msdosfs_helper getfh mnt
	atf_check -o ignore stat -H $(cat fh)
}
root_fh_fat32_cleanup()
{
	msdosfs_cleanup
}

atf_test_case remount_rw_exclusive cleanup
remount_rw_exclusive_head()
{
	atf_set "descr" "ro->rw remount gets exclusive access to the device"
	atf_set "require.user" "root"
}
remount_rw_exclusive_body()
{
	msdosfs_mkfs
	atf_check mount -u -o ro $(pwd)/mnt
	# Other writers are allowed under the ro mount, and fail the
	# upgrade while they have the device open.
	exec 3<>/dev/$(cat md_unit)
	atf_check -s exit:1 -e match:"Operation not permitted" \
	    mount -u -o rw $(pwd)/mnt
	exec 3<&-
	atf_check mount -u -o rw $(pwd)/mnt
	atf_check -s exit:1 -e match:"Operation not permitted" \
	    dd if=/dev/$(cat md_unit) of=/dev/$(cat md_unit) count=1 \
	    conv=notrunc

	# The same for the initial ro mount.
	atf_check umount mnt
	atf_check mount -t msdosfs -o ro /dev/$(cat md_unit) mnt
	exec 3<>/dev/$(cat md_unit)
	atf_check -s exit:1 -e match:"Operation not permitted" \
	    mount -u -o rw $(pwd)/mnt
	exec 3<&-
	atf_check mount -u -o rw $(pwd)/mnt
	atf_check -s exit:1 -e match:"Operation not permitted" \
	    dd if=/dev/$(cat md_unit) of=/dev/$(cat md_unit) count=1 \
	    conv=notrunc
}
remount_rw_exclusive_cleanup()
{
	msdosfs_cleanup
}

atf_test_case remount_rw_reload cleanup
remount_rw_reload_head()
{
	atf_set "descr" "ro->rw remount re-reads the volume changed under it"
	atf_set "require.user" "root"
}
remount_rw_reload_body()
{
	msdosfs_mkfs 4m "-F 16 -c 1"
	atf_check -e ignore dd if=/dev/random of=f.1 bs=1k count=32
	atf_check -e ignore dd if=/dev/random of=f.2 bs=1k count=8
	atf_check -e ignore dd if=/dev/random of=g bs=1k count=8
	atf_check -e ignore dd if=/dev/random of=h bs=1k count=64
	atf_check -e ignore dd if=/dev/random of=k bs=1k count=64
	atf_check cp f.1 mnt/f
	atf_check cp g mnt/g
	atf_check umount mnt
	atf_check -e ignore dd if=/dev/$(cat md_unit) of=img.1 bs=1m
	# The second image has f rewritten, g removed, and h added.
	atf_check mount -t msdosfs /dev/$(cat md_unit) mnt
	atf_check cp f.2 mnt/f
	atf_check rm mnt/g
	atf_check cp h mnt/h
	atf_check umount mnt
	atf_check -e ignore dd if=/dev/$(cat md_unit) of=img.2 bs=1m

	# Mount the first image ro with f and g open, and switch the
	# device to the second image under the mount.
	atf_check -e ignore dd if=img.1 of=/dev/$(cat md_unit) bs=1m
	atf_check mount -t msdosfs -o ro /dev/$(cat md_unit) mnt
	exec 3<mnt/f 4<mnt/g
	atf_check cmp mnt/f f.1
	atf_check -e ignore dd if=img.2 of=/dev/$(cat md_unit) bs=1m
	atf_check mount -u -o rw $(pwd)/mnt
	atf_check cmp mnt/f f.2
	# The vnode of the removed g is reclaimed.
	atf_check -s not-exit:0 -e ignore cat <&4
	atf_check -e ignore dd if=k of=mnt/f bs=1k seek=8 conv=notrunc
	atf_check cp k mnt/k
	exec 3<&- 4<&-
	atf_check umount mnt
	atf_check -o ignore fsck_msdosfs -n /dev/$(cat md_unit)
	atf_check mount -t msdosfs -o ro /dev/$(cat md_unit) mnt
	cat f.2 k >f.3
	atf_check cmp mnt/f f.3
	atf_check cmp mnt/h h
	atf_check cmp mnt/k k
}
remount_rw_reload_cleanup()
{
	msdosfs_cleanup
}

atf_test_case remount_rw_fsck cleanup
remount_rw_fsck_head()
{
	atf_set "descr" "ro->rw remount after fsck removed an open directory"
	atf_set "require.user" "root"
}
remount_rw_fsck_body()
{
	msdosfs_mkfs 1m "-F 12 -c 1"
	atf_check mkdir mnt/DIR
	atf_check -o save:mnt/DIR/FILE echo foo
	atf_check umount mnt
	msdosfs_bad_dotdot /dev/$(cat md_unit)
	atf_check mount -t msdosfs -o ro /dev/$(cat md_unit) mnt
	exec 3<mnt/DIR/FILE 4<mnt/DIR
	atf_check -o match:"Remove\? yes" \
	    fsck_msdosfs -y /dev/$(cat md_unit)
	atf_check mount -u -o rw $(pwd)/mnt

	# Fill the volume, so that file reuses the cluster of DIR.
	atf_check -s exit:1 -e ignore dd if=/dev/zero of=mnt/file bs=512
	atf_check fsync mnt/file
	atf_check cp mnt/file file
	# The vnodes are reclaimed.  Otherwise futimes() would write their
	# directory entries to the reused cluster.
	atf_check -s exit:1 -e match:"Bad file descriptor" \
	    $(atf_get_srcdir)/msdosfs_helper futimes <&3
	atf_check -s exit:1 -e match:"Bad file descriptor" \
	    $(atf_get_srcdir)/msdosfs_helper futimes <&4
	exec 3<&- 4<&-
	atf_check umount mnt
	atf_check -o ignore fsck_msdosfs -n /dev/$(cat md_unit)
	atf_check mount -t msdosfs -o ro /dev/$(cat md_unit) mnt
	atf_check cmp mnt/file file
}
remount_rw_fsck_cleanup()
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
	atf_add_test_case integrity_error
	atf_add_test_case unmount_unlinked
	atf_add_test_case integrity_error_unmount
	atf_add_test_case bad_cluster_link
	atf_add_test_case fat12_1k_sectors
	atf_add_test_case fat12_last_entry
	atf_add_test_case rename_short_target
	atf_add_test_case rename_short_target_root
	atf_add_test_case stale_fh_unlink
	atf_add_test_case stale_fh_rmdir
	atf_add_test_case stale_fh_rename
	atf_add_test_case stale_fh_fsck
	atf_add_test_case stale_fh_reuse
	atf_add_test_case bad_fh
	atf_add_test_case root_fh_fat32
	atf_add_test_case remount_rw_exclusive
	atf_add_test_case remount_rw_reload
	atf_add_test_case remount_rw_fsck
}

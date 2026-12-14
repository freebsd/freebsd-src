#
# Copyright (c) 2026 The FreeBSD Foundation
#
# This software was developed by Konstantin Belousov <kib@FreeBSD.org>
# under sponsorship from the FreeBSD Foundation.
#
# SPDX-License-Identifier: BSD-2-Clause
#

# Tests for the FAT size and the range of cluster numbers that
# fsck_msdosfs(8) derives from the BIOS Parameter Block.

# Print the little-endian integer of $2 bytes at the offset $1 in img.
getle()
{
	od -A n -t u1 -j $1 -N $2 img |
	    awk '{ for (i = NF; i > 0; i--) v = v * 256 + $i; print v }'
}

# Write the 32 bit little-endian value $2 at the offset $1 in img.
putle32()
{
	printf "$(printf '\\%03o\\%03o\\%03o\\%03o' $(($2 & 255)) \
	    $((($2 >> 8) & 255)) $((($2 >> 16) & 255)) $((($2 >> 24) & 255)))" |
	    dd of=img bs=1 seek=$1 conv=notrunc status=none
}

# Create a 64 MiB FAT32 file system with one sector clusters in img, with
# the additional newfs_msdos options $1, and read its geometry.  entries
# is the count of entries in one FAT.
mkimg()
{
	atf_check -o ignore -e ignore newfs_msdos -C 64m -F 32 -c 1 $1 img
	bps=$(getle 11 2)
	res=$(getle 14 2)
	nfats=$(getle 16 1)
	fatsz=$(getle 36 4)
	entries=$((fatsz * bps / 4))
}

atf_test_case fat_4g
fat_4g_head()
{
	atf_set "descr" "FAT of 4 GiB"
	atf_set "require.progs" "newfs_msdos fsck_msdosfs"
}
fat_4g_body()
{
	local secs

	mkimg
	secs=$((4294967296 / bps))
	putle32 36 ${secs}
	# Keep the data area valid for FAT32.
	putle32 32 $((res + nfats * secs + 131072))
	atf_check -s exit:8 -o match:"FAT size too large \(${secs} sectors\)" \
	    fsck_msdosfs -n img
}

atf_test_case clusters_past_fat
clusters_past_fat_head()
{
	atf_set "descr" "Two clusters past the FAT are not used"
	atf_set "require.progs" "newfs_msdos fsck_msdosfs"
}
clusters_past_fat_body()
{
	mkimg
	# Make the data area two clusters larger than the FAT describes.
	putle32 32 $((res + nfats * fatsz + entries))
	# The root directory takes one cluster, the rest is free.
	atf_check -o match:"\($((entries - 3)) clusters\)" \
	    -o not-match:"out of range" fsck_msdosfs -n img
}

atf_test_case clusters_past_small_fat
clusters_past_small_fat_head()
{
	atf_set "descr" "Clusters past a small FAT are not used"
	atf_set "require.progs" "newfs_msdos fsck_msdosfs"
}
clusters_past_small_fat_body()
{
	mkimg "-a 900"
	# Extend the data area to the end of the image, far past the FAT.
	putle32 32 $((64 * 1024 * 1024 / bps))
	atf_check -o match:"\($((entries - 3)) clusters\)" \
	    -o not-match:"out of range" fsck_msdosfs -n img
}

atf_init_test_cases()
{
	atf_add_test_case fat_4g
	atf_add_test_case clusters_past_fat
	atf_add_test_case clusters_past_small_fat
}

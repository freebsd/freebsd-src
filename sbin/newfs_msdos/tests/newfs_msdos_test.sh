#
# Copyright (c) 2026 The FreeBSD Foundation
#
# This software was developed by Konstantin Belousov <kib@FreeBSD.org>
# under sponsorship from the FreeBSD Foundation.
#
# SPDX-License-Identifier: BSD-2-Clause
#

# Print the little-endian integer of $2 bytes at the offset $1 in img.
getle()
{
	od -A n -t u1 -j $1 -N $2 img |
	    awk '{ for (i = NF; i > 0; i--) v = v * 256 + $i; print v }'
}

# Create a FAT$1 file system of the size $2 in img, with the additional
# newfs_msdos options $3.  Set clusters to the count of clusters in the
# data area, and check that it is reported, and that the FAT has entries
# for all of them.
check_clusters()
{
	local bps spc res nfats rds secs fatsz reported

	atf_check -o save:out -e ignore newfs_msdos -C $2 -F $1 $3 img
	bps=$(getle 11 2)
	spc=$(getle 13 1)
	res=$(getle 14 2)
	nfats=$(getle 16 1)
	rds=$((($(getle 17 2) * 32 + bps - 1) / bps))
	secs=$(getle 19 2)
	if [ ${secs} -eq 0 ]; then
		secs=$(getle 32 4)
	fi
	fatsz=$(getle 22 2)
	if [ ${fatsz} -eq 0 ]; then
		fatsz=$(getle 36 4)
	fi
	clusters=$(((secs - res - nfats * fatsz - rds) / spc))
	reported=$(sed -n 's/.* in \([0-9]*\) FAT[0-9]* clusters .*/\1/p' out)
	atf_check_equal '${clusters}' '${reported}'
	if [ ${clusters} -gt $((fatsz * bps * 8 / $1 - 2)) ]; then
		atf_fail "The FAT is too small for ${clusters} clusters"
	fi
}

atf_test_case cluster_count
cluster_count_head()
{
	atf_set "descr" "The cluster count with the data area aligned"
	atf_set "require.progs" "newfs_msdos"
}
cluster_count_body()
{
	check_clusters 12 4m
	check_clusters 16 64m
}

atf_test_case max_clusters
max_clusters_head()
{
	atf_set "descr" "Limit to the maximum cluster count of the FAT type"
	atf_set "require.progs" "newfs_msdos"
}
max_clusters_body()
{
	check_clusters 12 32m "-c 8"
	atf_check_equal 4084 '${clusters}'
	check_clusters 16 300m "-c 8"
	atf_check_equal 65524 '${clusters}'
}

atf_test_case min_clusters
min_clusters_head()
{
	atf_set "descr" "FAT32 just above the minimum cluster count"
	atf_set "require.progs" "newfs_msdos"
}
min_clusters_body()
{
	check_clusters 32 262800k "-c 8"
}

atf_test_case fat_size
fat_size_head()
{
	atf_set "descr" "Limit to the clusters that the FAT describes"
	atf_set "require.progs" "newfs_msdos"
}
fat_size_body()
{
	check_clusters 32 64m "-c 1"
	check_clusters 32 64m "-c 1 -a 900"
}

atf_init_test_cases()
{
	atf_add_test_case cluster_count
	atf_add_test_case max_clusters
	atf_add_test_case min_clusters
	atf_add_test_case fat_size
}

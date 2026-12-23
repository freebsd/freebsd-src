#
# Copyright (c) 2026 David Bidner
#
# SPDX-License-Identifier: BSD-2-Clause
#

common_head()
{
	atf_set "require.user" "root"
	atf_set "require.progs" \
	    "mdconfig mount umount mke2fs debugfs e2fsck dumpe2fs"
}

setup_ext2fs()
{
	IO="$(atf_get_srcdir)/ext2fs_io"
	if [ ! -x "$IO" ]; then
		atf_fail "ext2fs_io helper not found"
	fi
	kldstat -q -m ext2fs || kldload -n ext2fs ||
	    atf_skip "ext2fs is not available"
}

make_image()
{
	local bs prefill size

	size="$1"
	bs="$2"
	prefill="${3:-}"
	if [ "$prefill" = "prefill" ]; then
		dd if=/dev/zero bs=1M count="$size" 2>/dev/null |
		    tr '\0' 'Z' > img
	else
		truncate -s "${size}M" img
	fi
	atf_check -o ignore -e ignore mke2fs -q -t ext4 -b "$bs" \
	    -E nodiscard -F img "${size}M"
}

make_pattern()
{
	dd if=/dev/zero bs=4096 count="$2" 2>/dev/null |
	    tr '\0' "$3" > "$1"
}

dbfs_run()
{
	atf_check -o ignore -e ignore debugfs -w -R "$1" img
}

dbfs_file()
{
	atf_check -o ignore -e ignore debugfs -w -f "$1" img
}

layout()
{
	debugfs -R "ex $1" img 2>/dev/null |
	    awk '$6 == "-" && $9 == "-" {
		flag = ($12 == "Uninit") ? " Uninit" : "";
		printf "%s-%s %s%s\n", $5, $7, $11, flag
	    }'
}

check_layout()
{
	local exp1 expected file got got1 spec

	file="$1"
	shift
	expected=""
	for spec in "$@"; do
		if [ -n "$expected" ]; then
			expected="${expected}
${spec}"
		else
			expected="$spec"
		fi
	done
	got=$(layout "$file")
	if [ "$got" != "$expected" ]; then
		got1=$(printf '%s' "$got" | tr '\n' ';')
		exp1=$(printf '%s' "$expected" | tr '\n' ';')
		atf_skip "unexpected layout for $file: '$got1' != '$exp1'"
	fi
}

file_size()
{
	debugfs -R "stat $1" img 2>/dev/null |
	    awk '{for (i = 1; i <= NF; i++) if ($i == "Size:") {
		print $(i + 1); exit}}'
}

check_size()
{
	local expected got

	got=$(file_size "$1")
	expected="$2"
	if [ "$got" != "$expected" ]; then
		atf_skip "unexpected size for $1: $got, expected $expected"
	fi
}

expect_layout()
{
	local exp1 expected file got got1 spec

	file="$1"
	shift
	expected=""
	for spec in "$@"; do
		if [ -n "$expected" ]; then
			expected="${expected}
${spec}"
		else
			expected="$spec"
		fi
	done
	got=$(layout "$file")
	if [ "$got" != "$expected" ]; then
		got1=$(printf '%s' "$got" | tr '\n' ';')
		exp1=$(printf '%s' "$expected" | tr '\n' ';')
		atf_fail "unexpected layout for $file: '$got1' != '$exp1'"
	fi
}

expect_size()
{
	local expected got

	got=$(file_size "$1")
	expected="$2"
	if [ "$got" != "$expected" ]; then
		atf_fail "unexpected size for $1: $got, expected $expected"
	fi
}

mark_block()
{
	local block bs byte

	block="$1"
	bs="$2"
	byte="$3"
	if ! dd if=/dev/zero bs="$bs" count=1 2>/dev/null |
	    tr '\0' "$byte" |
	    dd of=img bs="$bs" seek="$block" conv=notrunc 2>/dev/null; then
		atf_fail "cannot mark physical block $block"
	fi
}

attach_md()
{
	atf_check -o save:md_unit mdconfig -a -t vnode -f "$(realpath img)"
}

detach_md()
{
	if [ -f md_unit ]; then
		atf_check mdconfig -d -u "$(cat md_unit)"
		rm -f md_unit
	fi
}

mount_rw()
{
	atf_check mkdir -p mnt
	atf_check mount -t ext2fs "/dev/$(cat md_unit)" mnt
}

mount_ro()
{
	atf_check mkdir -p mnt
	atf_check mount -t ext2fs -o ro "/dev/$(cat md_unit)" mnt
}

check_clean()
{
	if ! e2fsck -fn img > fsck.log 2>&1; then
		cat fsck.log
		atf_fail "e2fsck -fn reported errors"
	fi
}

fill_image_offline()
{
	local bs free

	bs="$1"
	free=$(dumpe2fs -h img 2>/dev/null |
	    awk '/^Free blocks:/ {print $3}')
	[ -n "$free" ] && [ "$free" -gt 0 ] ||
	    atf_fail "cannot determine free blocks: $free"
	{
		echo "write /dev/null /fill"
		echo "fallocate /fill 0 $((free - 1))"
		echo "sif /fill size $((free * bs))"
	} > fillcmds
	dbfs_file fillcmds
	free=$(dumpe2fs -h img 2>/dev/null |
	    awk '/^Free blocks:/ {print $3}')
	[ "$free" = "0" ] || atf_fail "filesystem not full: $free free blocks"
}

ext2fs_cleanup()
{
	umount -f mnt 2>/dev/null || true
	if [ -f md_unit ]; then
		mdconfig -d -u "$(cat md_unit)" 2>/dev/null || true
	fi
}

atf_test_case read_unwritten_extents cleanup
read_unwritten_extents_head()
{
	atf_set "descr" \
	    "unwritten extents and holes after them read as zeroes"
	common_head
}
read_unwritten_extents_body()
{
	local bs

	setup_ext2fs
	bs=4096
	make_image 16 "$bs" prefill
	make_pattern other 1 Q
	cat > cmds <<EOF
write /dev/null /unw
fallocate /unw 0 9
sif /unw size $((10 * bs))
write /dev/null /hole
fallocate /hole 0 3
sif /hole size $((8 * bs))
write other /other
EOF
	dbfs_file cmds
	check_layout /unw "0-9 10 Uninit"
	check_size /unw $((10 * bs))
	check_layout /hole "0-3 4 Uninit"
	check_size /hole $((8 * bs))
	check_layout /other "0-0 1"
	check_size /other "$bs"
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/unw 0 "$bs" 0
	atf_check "$IO" check mnt/unw $((5 * bs)) "$bs" 0
	atf_check "$IO" check mnt/unw $((9 * bs)) "$bs" 0
	atf_check "$IO" check mnt/hole $((4 * bs)) "$bs" 0
	atf_check "$IO" check mnt/hole $((7 * bs)) "$bs" 0
	atf_check "$IO" check mnt/other 0 "$bs" 0x51
	atf_check umount mnt
	detach_md
	check_clean
}
read_unwritten_extents_cleanup()
{
	ext2fs_cleanup
}

atf_test_case seek_data_hole cleanup
seek_data_hole_head()
{
	atf_set "descr" "SEEK_DATA and SEEK_HOLE across unwritten extents"
	common_head
}
seek_data_hole_body()
{
	local bs

	setup_ext2fs
	bs=4096
	make_image 16 "$bs"
	make_pattern data 16 A
	cat > cmds <<EOF
write data /f
punch /f 2 3
punch /f 4 7
fallocate /f 4 7
punch /f 10 11
punch /f 12 15
fallocate /f 12 15
sif /f size $((16 * bs))
EOF
	dbfs_file cmds
	check_layout /f "0-1 2" "4-7 4 Uninit" "8-9 2" \
	    "12-15 4 Uninit"
	check_size /f $((16 * bs))
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" seek mnt/f 0 data 0
	atf_check "$IO" seek mnt/f 0 hole $((2 * bs))
	atf_check "$IO" seek mnt/f $((bs + 1)) hole $((2 * bs))
	atf_check "$IO" seek mnt/f $((2 * bs)) data $((8 * bs))
	atf_check "$IO" seek mnt/f $((2 * bs)) hole $((2 * bs))
	atf_check "$IO" seek mnt/f $((4 * bs)) data $((8 * bs))
	atf_check "$IO" seek mnt/f $((4 * bs)) hole $((4 * bs))
	atf_check "$IO" seek mnt/f $((5 * bs)) data $((8 * bs))
	atf_check "$IO" seek mnt/f $((5 * bs + 100)) data $((8 * bs))
	atf_check "$IO" seek mnt/f $((5 * bs + 100)) \
	    hole $((5 * bs + 100))
	atf_check "$IO" seek mnt/f $((8 * bs)) data $((8 * bs))
	atf_check "$IO" seek mnt/f $((8 * bs)) hole $((10 * bs))
	atf_check "$IO" seek mnt/f $((8 * bs + 1)) hole $((10 * bs))
	atf_check "$IO" seek mnt/f $((10 * bs)) data enxio
	atf_check "$IO" seek mnt/f $((10 * bs)) hole $((10 * bs))
	atf_check "$IO" seek mnt/f $((12 * bs)) data enxio
	atf_check "$IO" seek mnt/f $((12 * bs)) hole $((12 * bs))
	atf_check "$IO" seek mnt/f $((12 * bs + 123)) \
	    hole $((12 * bs + 123))
	atf_check umount mnt
	detach_md
	check_clean
}
seek_data_hole_cleanup()
{
	ext2fs_cleanup
}

atf_test_case write_unwritten_begin_middle_end cleanup
write_unwritten_begin_middle_end_head()
{
	atf_set "descr" \
	    "write into unwritten extents at beginning, middle and end"
	common_head
}
write_unwritten_begin_middle_end_body()
{
	local bs

	setup_ext2fs
	bs=4096
	make_image 16 "$bs" prefill
	make_pattern data5 5 A
	make_pattern data9 9 B
	make_pattern data6 6 C
	cat > cmds <<EOF
write data5 /begin
punch /begin 0 2
fallocate /begin 0 2
sif /begin size $((5 * bs))
write data9 /middle
punch /middle 2 6
fallocate /middle 2 6
sif /middle size $((9 * bs))
write data6 /end
punch /end 3 5
fallocate /end 3 5
sif /end size $((6 * bs))
write /dev/null /whole
fallocate /whole 0 3
sif /whole size $((4 * bs))
EOF
	dbfs_file cmds
	check_layout /begin "0-2 3 Uninit" "3-4 2"
	check_size /begin $((5 * bs))
	check_layout /middle "0-1 2" "2-6 5 Uninit" "7-8 2"
	check_size /middle $((9 * bs))
	check_layout /end "0-2 3" "3-5 3 Uninit"
	check_size /end $((6 * bs))
	check_layout /whole "0-3 4 Uninit"
	check_size /whole $((4 * bs))
	check_clean
	attach_md
	mount_rw
	atf_check "$IO" pwrite mnt/begin 0 "$bs" 0x61
	atf_check "$IO" write mnt/begin $((bs + 128)) 256 0x62
	atf_check "$IO" pwrite mnt/middle $((2 * bs)) "$bs" 0x63
	atf_check "$IO" pwrite mnt/middle $((3 * bs + 100)) 200 0x64
	atf_check "$IO" mmap mnt/middle $((5 * bs + 64)) 128 0x65
	atf_check "$IO" pwrite mnt/end $((5 * bs)) "$bs" 0x66
	atf_check "$IO" pwrite mnt/whole 0 $((4 * bs)) 0x67
	atf_check sync
	atf_check umount mnt
	detach_md
	expect_layout /whole "0-3 4"
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/begin 0 "$bs" 0x61
	atf_check "$IO" check mnt/begin "$bs" 128 0
	atf_check "$IO" check mnt/begin $((bs + 128)) 256 0x62
	atf_check "$IO" check mnt/begin $((bs + 384)) $((bs - 384)) 0
	atf_check "$IO" check mnt/begin $((2 * bs)) "$bs" 0
	atf_check "$IO" check mnt/begin $((3 * bs)) $((2 * bs)) 0x41
	atf_check "$IO" check mnt/middle 0 $((2 * bs)) 0x42
	atf_check "$IO" check mnt/middle $((2 * bs)) "$bs" 0x63
	atf_check "$IO" check mnt/middle $((3 * bs)) 100 0
	atf_check "$IO" check mnt/middle $((3 * bs + 100)) 200 0x64
	atf_check "$IO" check mnt/middle $((3 * bs + 300)) \
	    $((bs - 300)) 0
	atf_check "$IO" check mnt/middle $((4 * bs)) "$bs" 0
	atf_check "$IO" check mnt/middle $((5 * bs)) 64 0
	atf_check "$IO" check mnt/middle $((5 * bs + 64)) 128 0x65
	atf_check "$IO" check mnt/middle $((5 * bs + 192)) \
	    $((bs - 192)) 0
	atf_check "$IO" check mnt/middle $((6 * bs)) "$bs" 0
	atf_check "$IO" check mnt/middle $((7 * bs)) $((2 * bs)) 0x42
	atf_check "$IO" check mnt/end 0 $((3 * bs)) 0x43
	atf_check "$IO" check mnt/end $((3 * bs)) "$bs" 0
	atf_check "$IO" check mnt/end $((4 * bs)) "$bs" 0
	atf_check "$IO" check mnt/end $((5 * bs)) "$bs" 0x66
	atf_check "$IO" check mnt/whole 0 $((4 * bs)) 0x67
	atf_check umount mnt
	detach_md
	check_clean
}
write_unwritten_begin_middle_end_cleanup()
{
	ext2fs_cleanup
}

atf_test_case unwritten_adjacent_initialized cleanup
unwritten_adjacent_initialized_head()
{
	atf_set "descr" \
	    "write into an unwritten extent next to an initialized extent"
	common_head
}
unwritten_adjacent_initialized_body()
{
	local bs

	setup_ext2fs
	bs=4096
	make_image 16 "$bs" prefill
	make_pattern data2 2 D
	make_pattern data10 10 E
	cat > cmds <<EOF
write data2 /adj
fallocate /adj 2 9
sif /adj size $((10 * bs))
write data10 /rev
punch /rev 0 7
fallocate /rev 0 7
sif /rev size $((10 * bs))
write data2 /wu
fallocate /wu 2 5
sif /wu size $((6 * bs))
EOF
	dbfs_file cmds
	check_layout /adj "0-1 2" "2-9 8 Uninit"
	check_size /adj $((10 * bs))
	check_layout /rev "0-7 8 Uninit" "8-9 2"
	check_size /rev $((10 * bs))
	check_layout /wu "0-1 2" "2-5 4 Uninit"
	check_size /wu $((6 * bs))
	check_clean
	attach_md
	mount_rw
	atf_check "$IO" pwrite mnt/adj $((2 * bs)) "$bs" 0x61
	atf_check "$IO" pwrite mnt/adj $((5 * bs + 100)) 200 0x62
	atf_check "$IO" pwrite mnt/rev $((6 * bs + 50)) 100 0x63
	atf_check "$IO" pwrite mnt/rev $((7 * bs)) "$bs" 0x64
	atf_check "$IO" pwrite mnt/wu "$bs" $((3 * bs)) 0x65
	atf_check sync
	atf_check umount mnt
	detach_md
	expect_layout /wu "0-3 4" "4-5 2 Uninit"
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/adj 0 $((2 * bs)) 0x44
	atf_check "$IO" check mnt/adj $((2 * bs)) "$bs" 0x61
	atf_check "$IO" check mnt/adj $((3 * bs)) $((2 * bs)) 0
	atf_check "$IO" check mnt/adj $((5 * bs)) 100 0
	atf_check "$IO" check mnt/adj $((5 * bs + 100)) 200 0x62
	atf_check "$IO" check mnt/adj $((5 * bs + 300)) \
	    $((bs - 300)) 0
	atf_check "$IO" check mnt/adj $((6 * bs)) $((4 * bs)) 0
	atf_check "$IO" check mnt/rev 0 $((6 * bs)) 0
	atf_check "$IO" check mnt/rev $((6 * bs)) 50 0
	atf_check "$IO" check mnt/rev $((6 * bs + 50)) 100 0x63
	atf_check "$IO" check mnt/rev $((6 * bs + 150)) \
	    $((bs - 150)) 0
	atf_check "$IO" check mnt/rev $((7 * bs)) "$bs" 0x64
	atf_check "$IO" check mnt/rev $((8 * bs)) $((2 * bs)) 0x45
	atf_check "$IO" check mnt/wu 0 "$bs" 0x44
	atf_check "$IO" check mnt/wu "$bs" $((3 * bs)) 0x65
	atf_check "$IO" check mnt/wu $((4 * bs)) $((2 * bs)) 0
	atf_check umount mnt
	detach_md
	check_clean
}
unwritten_adjacent_initialized_cleanup()
{
	ext2fs_cleanup
}

atf_test_case unwritten_holes_both_sides cleanup
unwritten_holes_both_sides_head()
{
	atf_set "descr" "unwritten extent with holes on both sides"
	common_head
}
unwritten_holes_both_sides_body()
{
	local bs

	setup_ext2fs
	bs=4096
	make_image 16 "$bs" prefill
	make_pattern data20 20 F
	cat > cmds <<EOF
write data20 /f
punch /f 0 3
punch /f 4 11
fallocate /f 4 11
punch /f 12 19
sif /f size $((20 * bs))
EOF
	dbfs_file cmds
	check_layout /f "4-11 8 Uninit"
	check_size /f $((20 * bs))
	check_clean
	attach_md
	mount_rw
	atf_check "$IO" check mnt/f 0 "$bs" 0
	atf_check "$IO" check mnt/f $((4 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((7 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((11 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((12 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((19 * bs)) "$bs" 0
	atf_check "$IO" pwrite mnt/f $((2 * bs)) "$bs" 0x61
	atf_check "$IO" pwrite mnt/f $((4 * bs)) "$bs" 0x62
	atf_check "$IO" pwrite mnt/f $((7 * bs + 128)) 256 0x63
	atf_check "$IO" pwrite mnt/f $((10 * bs)) $((4 * bs)) 0x64
	atf_check sync
	atf_check umount mnt
	detach_md
	expect_layout /f "2-2 1" "4-4 1" "5-6 2 Uninit" "7-7 1" \
	    "8-9 2 Uninit" "10-11 2" "12-13 2"
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/f 0 $((2 * bs)) 0
	atf_check "$IO" check mnt/f $((2 * bs)) "$bs" 0x61
	atf_check "$IO" check mnt/f $((3 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((4 * bs)) "$bs" 0x62
	atf_check "$IO" check mnt/f $((5 * bs)) $((2 * bs)) 0
	atf_check "$IO" check mnt/f $((7 * bs)) 128 0
	atf_check "$IO" check mnt/f $((7 * bs + 128)) 256 0x63
	atf_check "$IO" check mnt/f $((7 * bs + 384)) \
	    $((bs - 384)) 0
	atf_check "$IO" check mnt/f $((8 * bs)) $((2 * bs)) 0
	atf_check "$IO" check mnt/f $((10 * bs)) $((4 * bs)) 0x64
	atf_check "$IO" check mnt/f $((14 * bs)) $((6 * bs)) 0
	atf_check "$IO" seek mnt/f 0 data $((2 * bs))
	atf_check "$IO" seek mnt/f 0 hole 0
	atf_check "$IO" seek mnt/f $((3 * bs)) data $((4 * bs))
	atf_check "$IO" seek mnt/f $((3 * bs)) hole $((3 * bs))
	atf_check "$IO" seek mnt/f $((5 * bs)) data $((7 * bs))
	atf_check "$IO" seek mnt/f $((7 * bs + 128)) \
	    data $((7 * bs + 128))
	atf_check "$IO" seek mnt/f $((7 * bs + 128)) hole $((8 * bs))
	atf_check "$IO" seek mnt/f $((8 * bs)) data $((10 * bs))
	atf_check "$IO" seek mnt/f $((9 * bs + 50)) \
	    hole $((9 * bs + 50))
	atf_check "$IO" seek mnt/f $((11 * bs)) data $((11 * bs))
	atf_check "$IO" seek mnt/f $((13 * bs)) hole $((14 * bs))
	atf_check "$IO" seek mnt/f $((14 * bs)) data enxio
	atf_check umount mnt
	detach_md
	check_clean
}
unwritten_holes_both_sides_cleanup()
{
	ext2fs_cleanup
}

atf_test_case multiple_unwritten_extents cleanup
multiple_unwritten_extents_head()
{
	atf_set "descr" "multiple unwritten extents in one file"
	common_head
}
multiple_unwritten_extents_body()
{
	local bs ex p p4 p4_hex p_hex

	setup_ext2fs
	bs=4096
	make_image 16 "$bs" prefill
	make_pattern data16 16 G
	cat > cmds <<EOF
write data16 /f
punch /f 0 2
fallocate /f 0 2
punch /f 4 6
fallocate /f 4 6
punch /f 8 10
fallocate /f 8 10
sif /f size $((16 * bs))
write /dev/null /adj
fallocate /adj 0 7
sif /adj size $((8 * bs))
EOF
	dbfs_file cmds
	check_layout /f "0-2 3 Uninit" "3-3 1" "4-6 3 Uninit" \
	    "7-7 1" "8-10 3 Uninit" "11-15 5"
	check_size /f $((16 * bs))
	check_layout /adj "0-7 8 Uninit"
	check_size /adj $((8 * bs))
	ex=$(debugfs -R "ex /adj" img 2>/dev/null)
	p=$(echo "$ex" | awk '$3 == "1/" && $4 == "1" {print $8; exit}')
	[ -n "$p" ] || atf_skip "unexpected /adj fixture layout"
	p_hex=$(printf "0x%x" "$p")
	p4=$((p + 4))
	p4_hex=$(printf "0x%x" "$p4")
	# Split the single Uninit extent into two adjacent records:
	# block[0] = eh_magic | eh_entries << 16; block[3..5] are ee_block,
	# ee_len | ee_start_hi << 16, ee_start_lo; block[6..8] the second.
	# 0x8004 is 4 unwritten blocks (EXT_INIT_MAX_LEN + 4).
	dbfs_run "set_inode_field /adj block[0] 0x0002f30a"
	dbfs_run "set_inode_field /adj block[3] 0"
	dbfs_run "set_inode_field /adj block[4] 0x00008004"
	dbfs_run "set_inode_field /adj block[5] $p_hex"
	dbfs_run "set_inode_field /adj block[6] 4"
	dbfs_run "set_inode_field /adj block[7] 0x00008004"
	dbfs_run "set_inode_field /adj block[8] $p4_hex"
	check_layout /adj "0-3 4 Uninit" "4-7 4 Uninit"
	check_clean
	attach_md
	mount_rw
	atf_check "$IO" pwrite mnt/f "$bs" "$bs" 0x71
	atf_check "$IO" pwrite mnt/f $((5 * bs + 100)) 200 0x72
	atf_check "$IO" pwrite mnt/f $((9 * bs)) "$bs" 0x73
	atf_check "$IO" pwrite mnt/adj $((2 * bs)) $((4 * bs)) 0x76
	atf_check sync
	atf_check umount mnt
	detach_md
	expect_layout /adj "0-1 2 Uninit" "2-5 4" "6-7 2 Uninit"
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/f 0 "$bs" 0
	atf_check "$IO" check mnt/f "$bs" "$bs" 0x71
	atf_check "$IO" check mnt/f $((2 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((3 * bs)) "$bs" 0x47
	atf_check "$IO" check mnt/f $((4 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((5 * bs)) 100 0
	atf_check "$IO" check mnt/f $((5 * bs + 100)) 200 0x72
	atf_check "$IO" check mnt/f $((5 * bs + 300)) \
	    $((bs - 300)) 0
	atf_check "$IO" check mnt/f $((6 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((7 * bs)) "$bs" 0x47
	atf_check "$IO" check mnt/f $((8 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((9 * bs)) "$bs" 0x73
	atf_check "$IO" check mnt/f $((10 * bs)) "$bs" 0
	atf_check "$IO" check mnt/f $((11 * bs)) $((5 * bs)) 0x47
	atf_check "$IO" check mnt/adj 0 $((2 * bs)) 0
	atf_check "$IO" check mnt/adj $((2 * bs)) $((4 * bs)) 0x76
	atf_check "$IO" check mnt/adj $((6 * bs)) $((2 * bs)) 0
	atf_check umount mnt
	detach_md
	check_clean
}
multiple_unwritten_extents_cleanup()
{
	ext2fs_cleanup
}

atf_test_case max_initialized_32768 cleanup
max_initialized_32768_head()
{
	atf_set "descr" "write into a 32768-block initialized extent"
	common_head
}
max_initialized_32768_body()
{
	local bs ex l1 l2 p1 p2

	setup_ext2fs
	bs=4096
	truncate -s 1024M img
	# /pre fills block group 0 so e2fsprogs 1.47.4 places /w32768 on
	# one contiguous 32768-block run (same layout with default
	# metadata_csum; debugfs recomputes the inode checksum on edit).
	atf_check -o ignore -e ignore mke2fs -q -t ext4 -b "$bs" \
	    -F img 1024M
	cat > cmds <<EOF
write /dev/null /pre
fallocate /pre 0 30608
write /dev/null /w32768
fallocate /w32768 0 32767
sif /w32768 size $((32768 * bs))
EOF
	dbfs_file cmds
	check_layout /w32768 "0-32766 32767 Uninit" \
	    "32767-32767 1 Uninit"
	check_size /w32768 $((32768 * bs))
	ex=$(debugfs -R "ex /w32768" img 2>/dev/null)
	l1=$(echo "$ex" | awk '$3 == "1/" && $4 == "2" {print $11; exit}')
	p1=$(echo "$ex" | awk '$3 == "1/" && $4 == "2" {print $8; exit}')
	l2=$(echo "$ex" | awk '$3 == "2/" && $4 == "2" {print $11; exit}')
	p2=$(echo "$ex" | awk '$3 == "2/" && $4 == "2" {print $8; exit}')
	if [ "$l1" != "32767" ] || [ "$l2" != "1" ] ||
	    [ "$p2" != "$((p1 + 32767))" ]; then
		atf_skip "unexpected /w32768 fixture layout"
	fi
	# block[0] = eh_magic | eh_entries << 16 (one entry); block[3..5]
	# are ee_block, ee_len | ee_start_hi << 16 and ee_start_lo.  The
	# first two already name the allocated run, so only block[0] and
	# block[4] = 0x8000 (32768 initialized blocks) are changed.
	dbfs_run "set_inode_field /w32768 block[0] 0x0001f30a"
	dbfs_run "set_inode_field /w32768 block[4] 0x00008000"
	check_layout /w32768 "0-32767 32768"
	check_size /w32768 $((32768 * bs))
	mark_block "$p1" "$bs" M
	mark_block "$((p1 + 32767))" "$bs" M
	check_clean
	attach_md
	mount_rw
	atf_check "$IO" check mnt/w32768 0 "$bs" 0x4d
	atf_check "$IO" check mnt/w32768 $((32767 * bs)) "$bs" 0x4d
	atf_check "$IO" seek mnt/w32768 0 data 0
	atf_check "$IO" seek mnt/w32768 0 hole $((32768 * bs))
	atf_check "$IO" pwrite mnt/w32768 $((200 * bs)) "$bs" 0x56
	atf_check sync
	atf_check umount mnt
	detach_md
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/w32768 $((200 * bs)) "$bs" 0x56
	atf_check "$IO" check mnt/w32768 $((201 * bs)) "$bs" 0
	atf_check "$IO" check mnt/w32768 0 "$bs" 0x4d
	atf_check "$IO" check mnt/w32768 $((32767 * bs)) "$bs" 0x4d
	atf_check "$IO" seek mnt/w32768 0 data 0
	atf_check "$IO" seek mnt/w32768 0 hole $((32768 * bs))
	atf_check umount mnt
	detach_md
	check_clean
}
max_initialized_32768_cleanup()
{
	ext2fs_cleanup
}

atf_test_case max_unwritten_32767 cleanup
max_unwritten_32767_head()
{
	atf_set "descr" "read and write in a 32767-block unwritten extent"
	common_head
}
max_unwritten_32767_body()
{
	local bs ex l1 p1

	setup_ext2fs
	bs=4096
	truncate -s 1024M img
	# Same /pre-filled layout as max_initialized_32768 (e2fsprogs
	# 1.47.4): one contiguous 32767-block Uninit extent (raw 0xFFFF);
	# no raw inode edit is needed here.
	atf_check -o ignore -e ignore mke2fs -q -t ext4 -b "$bs" \
	    -F img 1024M
	cat > cmds <<EOF
write /dev/null /pre
fallocate /pre 0 30608
write /dev/null /u32767
fallocate /u32767 0 32766
sif /u32767 size $((32767 * bs))
EOF
	dbfs_file cmds
	check_layout /u32767 "0-32766 32767 Uninit"
	check_size /u32767 $((32767 * bs))
	ex=$(debugfs -R "ex /u32767" img 2>/dev/null)
	l1=$(echo "$ex" | awk '$3 == "1/" && $4 == "1" {print $11; exit}')
	p1=$(echo "$ex" | awk '$3 == "1/" && $4 == "1" {print $8; exit}')
	if [ "$l1" != "32767" ] || [ -z "$p1" ]; then
		atf_skip "unexpected /u32767 fixture layout"
	fi
	mark_block "$((p1 + 99))" "$bs" Z
	mark_block "$((p1 + 101))" "$bs" Z
	mark_block "$((p1 + 32766))" "$bs" Z
	check_clean
	attach_md
	mount_rw
	atf_check "$IO" check mnt/u32767 $((99 * bs)) "$bs" 0
	atf_check "$IO" check mnt/u32767 $((100 * bs)) "$bs" 0
	atf_check "$IO" check mnt/u32767 $((101 * bs)) "$bs" 0
	atf_check "$IO" check mnt/u32767 $((32766 * bs)) "$bs" 0
	atf_check "$IO" seek mnt/u32767 0 data enxio
	atf_check "$IO" seek mnt/u32767 0 hole 0
	atf_check "$IO" pwrite mnt/u32767 $((100 * bs)) "$bs" 0x57
	atf_check sync
	atf_check umount mnt
	detach_md
	expect_layout /u32767 "0-99 100 Uninit" "100-100 1" \
	    "101-32766 32666 Uninit"
	expect_size /u32767 $((32767 * bs))
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/u32767 $((99 * bs)) "$bs" 0
	atf_check "$IO" check mnt/u32767 $((100 * bs)) "$bs" 0x57
	atf_check "$IO" check mnt/u32767 $((101 * bs)) "$bs" 0
	atf_check "$IO" check mnt/u32767 $((32766 * bs)) "$bs" 0
	atf_check "$IO" check mnt/u32767 0 "$bs" 0
	atf_check "$IO" seek mnt/u32767 0 data $((100 * bs))
	atf_check "$IO" seek mnt/u32767 0 hole 0
	atf_check "$IO" seek mnt/u32767 $((100 * bs)) \
	    hole $((101 * bs))
	atf_check "$IO" seek mnt/u32767 $((101 * bs)) data enxio
	atf_check "$IO" seek mnt/u32767 $((32766 * bs)) \
	    hole $((32766 * bs))
	atf_check "$IO" seek mnt/u32767 $((32766 * bs)) data enxio
	atf_check umount mnt
	detach_md
	check_clean
}
max_unwritten_32767_cleanup()
{
	ext2fs_cleanup
}

atf_test_case truncate_keeps_unwritten cleanup
truncate_keeps_unwritten_head()
{
	atf_set "descr" "truncate keeps the unwritten flag on an extent tail"
	common_head
}
truncate_keeps_unwritten_body()
{
	local bs

	setup_ext2fs
	bs=4096
	make_image 16 "$bs"
	cat > cmds <<EOF
write /dev/null /u1
fallocate /u1 0 7
sif /u1 size $((8 * bs))
write /dev/null /u2
fallocate /u2 0 7
sif /u2 size $((8 * bs))
EOF
	dbfs_file cmds
	check_layout /u1 "0-7 8 Uninit"
	check_size /u1 $((8 * bs))
	check_layout /u2 "0-7 8 Uninit"
	check_size /u2 $((8 * bs))
	check_clean
	attach_md
	mount_rw
	atf_check truncate -s $((bs / 2)) mnt/u1
	atf_check truncate -s $((3 * bs)) mnt/u2
	atf_check sync
	atf_check umount mnt
	detach_md
	expect_layout /u1 "0-0 1 Uninit"
	expect_size /u1 $((bs / 2))
	expect_layout /u2 "0-2 3 Uninit"
	expect_size /u2 $((3 * bs))
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/u1 0 $((bs / 2)) 0
	atf_check "$IO" check mnt/u2 0 $((3 * bs)) 0
	atf_check umount mnt
	detach_md
	check_clean
}
truncate_keeps_unwritten_cleanup()
{
	ext2fs_cleanup
}

atf_test_case truncate_extend_unwritten cleanup
truncate_extend_unwritten_head()
{
	atf_set "descr" \
	    "truncate up with the last block in an unwritten extent"
	common_head
}
truncate_extend_unwritten_body()
{
	local bs

	setup_ext2fs
	bs=4096
	make_image 16 "$bs" prefill
	cat > cmds <<EOF
write /dev/null /u3
fallocate /u3 0 7
sif /u3 size $((bs / 2))
EOF
	dbfs_file cmds
	check_layout /u3 "0-7 8 Uninit"
	check_size /u3 $((bs / 2))
	check_clean
	dd if=/dev/zero bs=1024 count=1 2>/dev/null | tr '\0' 'Z' |
	    dd of=img bs=1024 seek=0 conv=notrunc 2>/dev/null
	dd if=img of=boot-before.bin bs=1024 count=1 2>/dev/null
	[ "$(tr -cd 'Z' < boot-before.bin | wc -c)" -eq 1024 ] ||
	    atf_fail "boot area marker was not written"
	attach_md
	mount_rw
	atf_check truncate -s 20000 mnt/u3
	atf_check sync
	atf_check umount mnt
	detach_md
	dd if=img of=boot-after.bin bs=1024 count=1 2>/dev/null
	cmp -s boot-before.bin boot-after.bin ||
	    atf_fail "truncate extend changed the boot area"
	expect_layout /u3 "0-7 8 Uninit"
	expect_size /u3 20000
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/u3 0 20000 0
	atf_check umount mnt
	detach_md
	check_clean
}
truncate_extend_unwritten_cleanup()
{
	ext2fs_cleanup
}

atf_test_case enospc_zeroout_fallback cleanup
enospc_zeroout_fallback_head()
{
	atf_set "descr" \
	    "ENOSPC zero-out fallback converts a small unwritten extent"
	common_head
}
enospc_zeroout_fallback_body()
{
	local bs i l layout p

	setup_ext2fs
	bs=1024
	truncate -s 8M img
	atf_check -o ignore -e ignore mke2fs -q -t ext4 -b "$bs" -m 0 \
	    -E nodiscard -F img 8M
	{
		echo "write /dev/null /big"
		i=0
		while [ "$i" -lt 83 ]; do
			l=$((i * 2))
			echo "fallocate /big $l $l"
			i=$((i + 1))
		done
		echo "fallocate /big 166 168"
		echo "sif /big size $((171 * bs))"
	} > cmds
	dbfs_file cmds
	layout=$(awk 'BEGIN {
	    for (i = 0; i < 83; i++) {
		l = i * 2;
		printf "%d-%d 1 Uninit\n", l, l;
	    }
	    print "166-168 3 Uninit";
	}')
	check_layout /big "$layout"
	check_size /big $((171 * bs))
	p=$(debugfs -R "ex /big" img 2>/dev/null |
	    awk '$3 == "84/" && $4 == "84" {print $8; exit}')
	[ -n "$p" ] || atf_skip "unexpected /big fixture layout"
	mark_block "$p" "$bs" Z
	mark_block "$((p + 2))" "$bs" Z
	fill_image_offline "$bs"
	check_clean
	attach_md
	mount_rw
	atf_check "$IO" pwrite mnt/big $((167 * bs)) "$bs" 0x51
	atf_check sync
	atf_check umount mnt
	detach_md
	layout=$(awk 'BEGIN {
	    for (i = 0; i < 83; i++) {
		l = i * 2;
		printf "%d-%d 1 Uninit\n", l, l;
	    }
	    print "166-168 3";
	}')
	expect_layout /big "$layout"
	expect_size /big $((171 * bs))
	check_clean
	attach_md
	mount_ro
	atf_check "$IO" check mnt/big $((167 * bs)) "$bs" 0x51
	atf_check "$IO" check mnt/big $((166 * bs)) "$bs" 0
	atf_check "$IO" check mnt/big $((168 * bs)) "$bs" 0
	atf_check umount mnt
	detach_md
	check_clean
}
enospc_zeroout_fallback_cleanup()
{
	ext2fs_cleanup
}

atf_test_case enospc_past_eof cleanup
enospc_past_eof_head()
{
	atf_set "descr" \
	    "ENOSPC fallback does not convert an extent past EOF"
	common_head
}
enospc_past_eof_body()
{
	local bs free i l layout

	setup_ext2fs
	bs=1024
	truncate -s 8M img
	atf_check -o ignore -e ignore mke2fs -q -t ext4 -b "$bs" -m 0 \
	    -E nodiscard -F img 8M
	{
		echo "write /dev/null /big"
		echo "fallocate /big 0 15"
		i=0
		while [ "$i" -lt 83 ]; do
			l=$((17 + i * 2))
			echo "fallocate /big $l $l"
			i=$((i + 1))
		done
		echo "sif /big size $bs"
	} > cmds
	dbfs_file cmds
	layout=$(awk 'BEGIN {
	    print "0-15 16 Uninit";
	    for (i = 0; i < 83; i++) {
		l = 17 + i * 2;
		printf "%d-%d 1 Uninit\n", l, l;
	    }
	}')
	check_layout /big "$layout"
	check_size /big "$bs"
	fill_image_offline "$bs"
	debugfs -R "ex /big" img 2>/dev/null > ex-before.txt
	check_clean
	attach_md
	mount_rw
	if "$IO" pwrite mnt/big 0 "$bs" 0x51 2>err.txt; then
		atf_fail "write into past-EOF unwritten extent succeeded"
	fi
	grep -q "No space left" err.txt ||
	    atf_fail "expected ENOSPC: $(cat err.txt)"
	atf_check sync
	atf_check umount mnt
	detach_md
	debugfs -R "ex /big" img 2>/dev/null > ex-after.txt
	diff -u ex-before.txt ex-after.txt || atf_fail "extent tree changed"
	expect_size /big "$bs"
	free=$(dumpe2fs -h img 2>/dev/null |
	    awk '/^Free blocks:/ {print $3}')
	[ "$free" = "0" ] || atf_fail "free blocks changed to $free"
	check_clean
}
enospc_past_eof_cleanup()
{
	ext2fs_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case read_unwritten_extents
	atf_add_test_case seek_data_hole
	atf_add_test_case write_unwritten_begin_middle_end
	atf_add_test_case unwritten_adjacent_initialized
	atf_add_test_case unwritten_holes_both_sides
	atf_add_test_case multiple_unwritten_extents
	atf_add_test_case max_initialized_32768
	atf_add_test_case max_unwritten_32767
	atf_add_test_case truncate_keeps_unwritten
	atf_add_test_case truncate_extend_unwritten
	atf_add_test_case enospc_zeroout_fallback
	atf_add_test_case enospc_past_eof
}

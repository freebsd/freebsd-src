#
# Copyright (c) 2026 Kyle Evans <kevans@FreeBSD.org>
#
# SPDX-License-Identifier: BSD-2-Clause
#

PREFIX="atf_binmisc_"
NAME="${PREFIX}test"
# Chosen to not collide with any other image activator's magic.
MAGIC='\x01BMT'
# The same, for printf(1), which doesn't do \x escapes.
IMAGE='\001BMT'

binmisc_head()
{
	atf_set require.user root
	atf_set require.kmods imgact_binmisc
	atf_set require.progs binmiscctl
}

binmisc_cleanup()
{
	binmiscctl list 2>/dev/null | awk -v pfx="^name: $PREFIX" \
	    '$0 ~ pfx { print $2 }' | while read name; do
		binmiscctl remove "$name"
	done
}

# make_image file printf-contents [offset]
make_image()
{
	local file="$1" pstr="$2" offs="${3:-0}"

	truncate -s "$offs" "$file"
	printf "$pstr" >> "$file"
	chmod +x "$file"
}

atf_test_case manage cleanup
manage_head()
{
	atf_set descr "Add, lookup, list, disable, enable, and remove"
	binmisc_head
}

manage_body()
{
	atf_check binmiscctl add $NAME -i "/bin/echo	 one  ##two #a" \
	    -m $MAGIC -s 4 -e
	atf_check -s not-exit:0 -e match:"not unique" \
	    binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4

	# Whitespace in the interpreter is normalized.
	atf_check -o save:lookup.out binmiscctl lookup $NAME
	atf_check -o match:"^interpreter: /bin/echo one ##two #a\$" \
	    -o match:"^flags: ENABLED \$" \
	    -o match:"^magic: 0x01 0x42 0x4d 0x54 \$" cat lookup.out
	atf_check -o match:"^name: $NAME\$" binmiscctl list

	atf_check binmiscctl disable $NAME
	atf_check -o match:"^flags: \$" binmiscctl lookup $NAME
	atf_check binmiscctl enable $NAME
	atf_check -o match:"^flags: ENABLED \$" binmiscctl lookup $NAME

	atf_check binmiscctl remove $NAME
	atf_check -s not-exit:0 -e match:"not found" binmiscctl lookup $NAME
	atf_check -s not-exit:0 -e match:"not found" binmiscctl remove $NAME
}

manage_cleanup()
{
	binmisc_cleanup
}

atf_test_case bad_macro cleanup
bad_macro_head()
{
	atf_set descr "Only ## and #a macros are accepted"
	binmisc_head
}

bad_macro_body()
{
	for interp in "/bin/echo #b" "/bin/echo #" "/bin/echo # a"; do
		atf_check -s not-exit:0 -e match:"Invalid" \
		    binmiscctl add $NAME -i "$interp" -m $MAGIC -s 4
	done
}

bad_macro_cleanup()
{
	binmisc_cleanup
}

atf_test_case exec_basic cleanup
exec_basic_head()
{
	atf_set descr "Matching images run with the interpreter"
	binmisc_head
}

exec_basic_body()
{
	make_image image $IMAGE
	atf_check binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4 -e
	atf_check -o inline:"./image arg1\n" ./image arg1

	atf_check binmiscctl disable $NAME
	atf_check -s exit:1 -e match:"Exec format error" \
	    "$(atf_get_srcdir)/binmisc_helper" exec ./image arg1
}

exec_basic_cleanup()
{
	binmisc_cleanup
}

atf_test_case exec_args cleanup
exec_args_head()
{
	atf_set descr "Interpreter arguments and macros are expanded"
	binmisc_head
}

exec_args_body()
{
	make_image image $IMAGE
	atf_check binmiscctl add $NAME -i "/bin/echo one ##two #a#a" \
	    -m $MAGIC -s 4 -e
	atf_check -o inline:"one #two ./image./image ./image arg1\n" \
	    ./image arg1
}

exec_args_cleanup()
{
	binmisc_cleanup
}

atf_test_case exec_mask_offset cleanup
exec_mask_offset_head()
{
	atf_set descr "Masked magic at an offset matches"
	binmisc_head
}

exec_mask_offset_body()
{
	make_image image '\001BMX' 100

	atf_check binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4 -o 100 -e
	atf_check -s exit:1 -e match:"Exec format error" \
	    "$(atf_get_srcdir)/binmisc_helper" exec ./image
	atf_check binmiscctl remove $NAME

	atf_check binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4 -o 100 -e \
	    -M '\xff\xff\xff\x00'
	atf_check -o inline:"./image\n" ./image
}

exec_mask_offset_cleanup()
{
	binmisc_cleanup
}

atf_test_case exec_pre_open cleanup
exec_pre_open_head()
{
	atf_set descr "Pre-opened interpreters are executed"
	binmisc_head
}

exec_pre_open_body()
{
	make_image image $IMAGE
	atf_check binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4 -e -p
	atf_check -o match:"^flags: ENABLED PRE_OPEN \$" binmiscctl lookup $NAME
	atf_check -o inline:"./image\n" ./image
}

exec_pre_open_cleanup()
{
	binmisc_cleanup
}

#
# Regression tests.  Where possible, entries are added disabled so that a
# kernel with the bug doesn't apply them to every exec on the system.
#

atf_test_case exec_high_magic cleanup
exec_high_magic_head()
{
	atf_set descr "Magic bytes >= 0x80 match without a mask"
	binmisc_head
}

exec_high_magic_body()
{
	make_image image '\261\245BM'
	atf_check binmiscctl add $NAME -i /bin/echo -m '\xb1\xa5BM' -s 4 -e
	atf_check -o inline:"./image\n" ./image
}

exec_high_magic_cleanup()
{
	binmisc_cleanup
}

atf_test_case moffset_overflow cleanup
moffset_overflow_head()
{
	atf_set descr "Magic offset + size may not wrap"
	binmisc_head
}

moffset_overflow_body()
{
	local pgsz

	# IBE_MATCH_MAX is PAGE_SIZE.
	pgsz=$(sysctl -n hw.pagesize)

	atf_check binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4 \
	    -o $((pgsz - 4))
	atf_check binmiscctl remove $NAME
	atf_check -s not-exit:0 -e match:"Invalid" \
	    binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4 -o $((pgsz - 3))
	atf_check -s not-exit:0 -e match:"Invalid" \
	    binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4 \
	    -o $((0x100000000 - 4))
}

moffset_overflow_cleanup()
{
	binmisc_cleanup
}

atf_test_case unterminated cleanup
unterminated_head()
{
	atf_set descr "Names and interpreters must be terminated"
	binmisc_head
}

unterminated_body()
{
	atf_check -s exit:1 -e match:"Invalid argument" \
	    "$(atf_get_srcdir)/binmisc_helper" add-unterminated name $PREFIX
	atf_check -s exit:1 -e match:"Invalid argument" \
	    "$(atf_get_srcdir)/binmisc_helper" add-unterminated interp $NAME
}

unterminated_cleanup()
{
	binmisc_cleanup
}

atf_test_case entry_limit cleanup
entry_limit_head()
{
	atf_set descr "No more than IBE_MAX_ENTRIES may be added"
	binmisc_head
}

entry_limit_body()
{
	local cnt i max=64

	cnt=$(binmiscctl list | grep -c '^name: ')
	i=0
	while [ $cnt -lt $max ]; do
		atf_check binmiscctl add $PREFIX$i -i /bin/echo -m $MAGIC -s 4
		cnt=$((cnt + 1))
		i=$((i + 1))
	done

	atf_check -s not-exit:0 -e match:"no more room" \
	    binmiscctl add $NAME -i /bin/echo -m $MAGIC -s 4
}

entry_limit_cleanup()
{
	binmisc_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case manage
	atf_add_test_case bad_macro
	atf_add_test_case exec_basic
	atf_add_test_case exec_args
	atf_add_test_case exec_mask_offset
	atf_add_test_case exec_pre_open
	atf_add_test_case exec_high_magic
	atf_add_test_case moffset_overflow
	atf_add_test_case unterminated
	atf_add_test_case entry_limit
}

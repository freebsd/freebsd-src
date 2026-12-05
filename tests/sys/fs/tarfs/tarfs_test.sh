#!/bin/sh
#-
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2023-2024 Klara, Inc.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions
# are met:
# 1. Redistributions of source code must retain the above copyright
#    notice, this list of conditions and the following disclaimer.
# 2. Redistributions in binary form must reproduce the above copyright
#    notice, this list of conditions and the following disclaimer in the
#    documentation and/or other materials provided with the distribution.
#
# THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
# ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
# IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
# FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
# DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
# OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
# HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
# LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
# OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
# SUCH DAMAGE.
#

mnt="$(realpath ${TMPDIR:-/tmp})/mnt"

# expected SHA256 checksum of file contained in test tarball
sum=4da2143234486307bb44eaa610375301781a577d1172f362b88bb4b1643dee62

tar() {
	if [ -n "${TARFS_USE_GNU_TAR}" ] ; then
		gtar --posix --absolute-names "$@"
	else
		bsdtar "$@"
	fi
}

mktar() {
	"$(atf_get_srcdir)"/mktar ${TARFS_USE_GNU_TAR+-g} "$@"
}

tarsum() {
	"$(atf_get_srcdir)"/tarsum
}

tarfs_setup() {
	mkdir "${mnt}"
}

tarfs_cleanup() {
	umount -f "${mnt}" 2>/dev/null || true
}

atf_test_case tarfs_basic cleanup
tarfs_basic_head() {
	atf_set "descr" "Basic function test"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_basic_body() {
	tarfs_setup
	local tarball="${PWD}/tarfs_test.tar.zst"
	mktar "${tarball}"
	atf_check mount -rt tarfs "${tarball}" "${mnt}"
	atf_check -o match:"^${tarball} on ${mnt} \(tarfs," mount
	atf_check test "${mnt}"/sparse_file -ef "${mnt}"/hard_link
	atf_check test "${mnt}"/sparse_file -ef "${mnt}"/short_link
	atf_check test "${mnt}"/sparse_file -ef "${mnt}"/long_link
	atf_check -o inline:"${sum}\n" sha256 -q "${mnt}"/sparse_file
	atf_check -o inline:"2,40755\n" stat -f%l,%p "${mnt}"/directory
	atf_check -o inline:"1,100644\n" stat -f%l,%p "${mnt}"/file
	atf_check -o inline:"2,100644\n" stat -f%l,%p "${mnt}"/hard_link
	atf_check -o inline:"1,120755\n" stat -f%l,%p "${mnt}"/long_link
	atf_check -o inline:"1,120755\n" stat -f%l,%p "${mnt}"/short_link
	atf_check -o inline:"2,100644\n" stat -f%l,%p "${mnt}"/sparse_file
	atf_check -o inline:"3,40755\n" stat -f%l,%p "${mnt}"
}
tarfs_basic_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_basic_gnu cleanup
tarfs_basic_gnu_head() {
	atf_set "descr" "Basic function test using GNU tar"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
	atf_set "require.progs" "gtar"
}
tarfs_basic_gnu_body() {
	TARFS_USE_GNU_TAR=true
	tarfs_basic_body
}
tarfs_basic_gnu_cleanup() {
	tarfs_basic_cleanup
}

atf_test_case tarfs_notdir_device cleanup
tarfs_notdir_device_head() {
	atf_set "descr" "Regression test for PR 269519 and 269561"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_notdir_device_body() {
	tarfs_setup
	atf_check mknod d b 0xdead 0xbeef
	tar -cf tarfs_notdir.tar d
	rm d
	mkdir d
	echo "boom" >d/f
	tar -rf tarfs_notdir.tar d/f
	atf_check -s not-exit:0 -e match:"Invalid" \
	    mount -rt tarfs tarfs_notdir.tar "${mnt}"
}
tarfs_notdir_device_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_notdir_device_gnu cleanup
tarfs_notdir_device_gnu_head() {
	atf_set "descr" "Regression test for PR 269519 and 269561 using GNU tar"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
	atf_set "require.progs" "gtar"
}
tarfs_notdir_device_gnu_body() {
	TARFS_USE_GNU_TAR=true
	tarfs_notdir_device_body
}
tarfs_notdir_device_gnu_cleanup() {
	tarfs_notdir_device_cleanup
}

atf_test_case tarfs_notdir_dot cleanup
tarfs_notdir_dot_head() {
	atf_set "descr" "Regression test for PR 269519 and 269561"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_notdir_dot_body() {
	tarfs_setup
	echo "hello" >d
	tar -cf tarfs_notdir.tar d
	rm d
	mkdir d
	echo "world" >d/f
	tar -rf tarfs_notdir.tar d/./f
	atf_check -s not-exit:0 -e match:"Invalid" \
	    mount -rt tarfs tarfs_notdir.tar "${mnt}"
}
tarfs_notdir_dot_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_notdir_dot_gnu cleanup
tarfs_notdir_dot_gnu_head() {
	atf_set "descr" "Regression test for PR 269519 and 269561 using GNU tar"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
	atf_set "require.progs" "gtar"
}
tarfs_notdir_dot_gnu_body() {
	TARFS_USE_GNU_TAR=true
	tarfs_notdir_dot_body
}
tarfs_notdir_dot_gnu_cleanup() {
	tarfs_notdir_dot_cleanup
}

atf_test_case tarfs_notdir_dotdot cleanup
tarfs_notdir_dotdot_head() {
	atf_set "descr" "Regression test for PR 269519 and 269561"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_notdir_dotdot_body() {
	tarfs_setup
	echo "hello" >d
	tar -cf tarfs_notdir.tar d
	rm d
	mkdir d
	echo "world" >f
	tar -rf tarfs_notdir.tar d/../f
	atf_check -s not-exit:0 -e match:"Invalid" \
	    mount -rt tarfs tarfs_notdir.tar "${mnt}"
}
tarfs_notdir_dotdot_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_notdir_dotdot_gnu cleanup
tarfs_notdir_dotdot_gnu_head() {
	atf_set "descr" "Regression test for PR 269519 and 269561 using GNU tar"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
	atf_set "require.progs" "gtar"
}
tarfs_notdir_dotdot_gnu_body() {
	TARFS_USE_GNU_TAR=true
	tarfs_notdir_dotdot_body
}
tarfs_notdir_dotdot_gnu_cleanup() {
	tarfs_notdir_dotdot_cleanup
}

atf_test_case tarfs_notdir_file cleanup
tarfs_notdir_file_head() {
	atf_set "descr" "Regression test for PR 269519 and 269561"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_notdir_file_body() {
	tarfs_setup
	echo "hello" >d
	tar -cf tarfs_notdir.tar d
	rm d
	mkdir d
	echo "world" >d/f
	tar -rf tarfs_notdir.tar d/f
	atf_check -s not-exit:0 -e match:"Invalid" \
	    mount -rt tarfs tarfs_notdir.tar "${mnt}"
}
tarfs_notdir_file_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_notdir_file_gnu cleanup
tarfs_notdir_file_gnu_head() {
	atf_set "descr" "Regression test for PR 269519 and 269561 using GNU tar"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
	atf_set "require.progs" "gtar"
}
tarfs_notdir_file_gnu_body() {
	TARFS_USE_GNU_TAR=true
	tarfs_notdir_file_body
}
tarfs_notdir_file_gnu_cleanup() {
	tarfs_notdir_file_cleanup
}

atf_test_case tarfs_emptylink cleanup
tarfs_emptylink_head() {
	atf_set "descr" "Regression test for PR 277360: empty link target"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_emptylink_body() {
	tarfs_setup
	touch z
	ln -f z hard
	ln -fs z soft
	tar -cf - z hard soft | dd bs=512 skip=1 | tr z '\0' | \
		tarsum >> tarfs_emptylink.tar
	atf_check -s not-exit:0 -e match:"Invalid" \
		  mount -rt tarfs tarfs_emptylink.tar "${mnt}"
}
tarfs_emptylink_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_linktodir cleanup
tarfs_linktodir_head() {
	atf_set "descr" "Regression test for PR 277360: link to directory"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_linktodir_body() {
	tarfs_setup
	mkdir d
	tar -cf - d | dd bs=512 count=1 > tarfs_linktodir.tar
	rmdir d
	touch d
	ln -f d link
	tar -cf - d link | dd bs=512 skip=1 >> tarfs_linktodir.tar
	atf_check -s not-exit:0 -e match:"Invalid" \
		  mount -rt tarfs tarfs_linktodir.tar "${mnt}"
}
tarfs_linktodir_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_linktononexistent cleanup
tarfs_linktononexistent_head() {
	atf_set "descr" "Regression test for PR 277360: link to nonexistent target"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_linktononexistent_body() {
	tarfs_setup
	touch f
	ln -f f link
	tar -cf - f link | dd bs=512 skip=1 >> tarfs_linktononexistent.tar
	atf_check -s not-exit:0 -e match:"Invalid" \
		  mount -rt tarfs tarfs_linktononexistent.tar "${mnt}"
}
tarfs_linktononexistent_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_checksum cleanup
tarfs_checksum_head() {
	atf_set "descr" "Verify that the checksum covers header padding"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_checksum_body() {
	tarfs_setup
	touch f
	tar -cf tarfs_checksum.tar f
	truncate -s 500 tarfs_checksum.tar
	printf "\1\1\1\1\1\1\1\1\1\1\1\1" >> tarfs_checksum.tar
	dd if=/dev/zero bs=512 count=2 >> tarfs_checksum.tar
	hexdump -C tarfs_checksum.tar
	atf_check -s not-exit:0 -e match:"Invalid" \
		  mount -rt tarfs tarfs_checksum.tar "${mnt}"
}
tarfs_checksum_cleanup() {
	tarfs_cleanup
}

# Build an archive with the exact PAX records supplied in pax-header.
# Use USTAR so the first header describes pax-header itself.
tarfs_pax_raw_archive() {
	printf 'first\n' >file
	printf 'second\n' >next
	atf_check tar --format=ustar -cf pax.tar pax-header file next

	# Change typeflag to 'x' (PAX header) and recalculate the checksum
	printf x | atf_check dd of=pax.tar bs=1 seek=156 \
	    conv=notrunc status=none
	atf_check "$(atf_get_srcdir)/tarsum" -o tarfs_pax.tar pax.tar
}

atf_test_case tarfs_pax_overrides cleanup
tarfs_pax_overrides_head() {
	atf_set "descr" \
	    "PAX path/size overrides affect one entry, unknown keys are ignored"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_overrides_body() {
	tarfs_setup

	# Rename "file" to "renamed" and shorten "first\n" from 6 to 5 bytes.
	# An unknown key (TARFS.test) must be ignored
	printf '%s\n' \
	    '16 path=renamed' \
	    '20 TARFS.test=value' \
	    '9 size=5' >pax-header

	tarfs_pax_raw_archive
	atf_check mount -rt tarfs tarfs_pax.tar "${mnt}"

	# The PAX header is metadata, and "file" now has the overridden name
	atf_check test ! -e "${mnt}/pax-header"
	atf_check test ! -e "${mnt}/file"
	atf_check -o inline:'5\n' stat -f%z "${mnt}/renamed"
	atf_check -o inline:'first' cat "${mnt}/renamed"

	# PAX attributes apply to one entry only: "next" keeps all 7 bytes.
	atf_check -o inline:'7\n' stat -f%z "${mnt}/next"
	atf_check -o file:next cat "${mnt}/next"
}
tarfs_pax_overrides_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_invalid_record cleanup
tarfs_pax_invalid_record_head() {
	atf_set "descr" "Reject invalid PAX record lengths and separators"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_invalid_record_body() {
	tarfs_setup
	local record
	# Invalid lengths, missing separators, and truncated records.
	for record in '0 path=renamed\n' '7 path=renamed\n' \
	    '99 path=renamed\n' '999999999999999999999999999999 path=renamed\n' \
	    '15path=renamed\n' '16 path renamed\n' '9999' '1 x' '2 x' '3 x'; do
		echo "Testing PAX record ${record}"
		printf '%b' "${record}" >pax-header
		tarfs_pax_raw_archive
		atf_check -s not-exit:0 -e match:"Invalid" \
		    mount -rt tarfs tarfs_pax.tar "${mnt}"
	done
}
tarfs_pax_invalid_record_cleanup() {
	tarfs_cleanup
}

# Emit a record, including its decimal length and trailing newline.
tarfs_pax_record() {
	local body length actual

	body="$1=$2"
	length=$((${#body} + 3))
	while :; do
		actual=$((${#length} + ${#body} + 2))
		[ "${actual}" -eq "${length}" ] && break
		length=${actual}
	done
	printf '%s %s\n' "${length}" "${body}"
}

atf_test_case tarfs_pax_binary_xattr cleanup
tarfs_pax_binary_xattr_head() {
	atf_set "descr" "Ignore binary PAX xattrs and process subsequent records"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_binary_xattr_body() {
	tarfs_setup

	printf '38 SCHILY.xattr.user.tarfs_review=A\000B\n' >pax-header
	tarfs_pax_record path renamed >>pax-header
	tarfs_pax_raw_archive
	atf_check mount -rt tarfs tarfs_pax.tar "${mnt}"
	atf_check test ! -e "${mnt}/file"
	atf_check -o file:file cat "${mnt}/renamed"
	atf_check -o file:next cat "${mnt}/next"
}
tarfs_pax_binary_xattr_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_numbers cleanup
tarfs_pax_numbers_head() {
	atf_set "descr" "Reject invalid and out-of-range PAX sizes"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_numbers_body() {
	tarfs_setup
	local value

	for value in '' '+1' '-1' ' 1' '1 ' '1x' \
	    18446744073709551615 18446744073709551616; do
		tarfs_pax_record size "${value}" >pax-header
		tarfs_pax_raw_archive
		atf_check -s not-exit:0 -e not-empty \
		    mount -rt tarfs tarfs_pax.tar "${mnt}"
	done
}
tarfs_pax_numbers_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_empty_path cleanup
tarfs_pax_empty_path_head() {
	atf_set "descr" "Reject empty PAX paths before path lookup"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_empty_path_body() {
	tarfs_setup
	local key

	for key in path GNU.sparse.name; do
		tarfs_pax_record "${key}" '' >pax-header
		tarfs_pax_raw_archive
		atf_check -s not-exit:0 -e match:"Invalid" \
		    mount -rt tarfs tarfs_pax.tar "${mnt}"
	done
}
tarfs_pax_empty_path_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_zero_size cleanup
tarfs_pax_zero_size_head() {
	atf_set "descr" "PAX size zero overrides USTAR without skipping entries"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_zero_size_body() {
	tarfs_setup
	tarfs_pax_record size 0 >pax-header
	tarfs_pax_raw_archive
	# Remove file's data block, retaining its nonzero USTAR size field.
	atf_check -o save:zero.tar dd if=tarfs_pax.tar bs=512 \
	    count=3 status=none
	dd if=tarfs_pax.tar bs=512 skip=4 status=none >>zero.tar
	atf_check mount -rt tarfs zero.tar "${mnt}"
	atf_check -o inline:'0\n' stat -f%z "${mnt}/file"
	atf_check -o file:next cat "${mnt}/next"
}
tarfs_pax_zero_size_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_flags cleanup
tarfs_pax_flags_head() {
	atf_set "descr" "Decode a single PAX file flags record"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_flags_body() {
	tarfs_setup
	local value

	for value in nodump 'nodump,'; do
		tarfs_pax_record SCHILY.fflags "${value}" >pax-header
		tarfs_pax_raw_archive
		atf_check mount -rt tarfs tarfs_pax.tar "${mnt}"
		atf_check -o inline:'nodump\n' stat -f%Sf "${mnt}/file"
		atf_check umount "${mnt}"
	done
}
tarfs_pax_flags_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_invalid_flags cleanup
tarfs_pax_invalid_flags_head() {
	atf_set "descr" "Reject an unknown flag at the end of a PAX flag list"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_invalid_flags_body() {
	tarfs_setup
	local value

	for value in bogus 'nodump,bogus'; do
		tarfs_pax_record SCHILY.fflags "${value}" >pax-header
		tarfs_pax_raw_archive
		atf_check -s not-exit:0 -e not-empty \
		    mount -rt tarfs tarfs_pax.tar "${mnt}"
	done
}
tarfs_pax_invalid_flags_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_flags_override cleanup
tarfs_pax_flags_override_head() {
	atf_set "descr" "The last PAX flags record replaces earlier flags"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_flags_override_body() {
	tarfs_setup
	tarfs_pax_record SCHILY.fflags nodump >pax-header
	tarfs_pax_record SCHILY.fflags '' >>pax-header
	tarfs_pax_raw_archive
	atf_check mount -rt tarfs tarfs_pax.tar "${mnt}"
	atf_check -o inline:'0\n' stat -f%f "${mnt}/file"
}
tarfs_pax_flags_override_cleanup() {
	tarfs_cleanup
}

# Build a sparse archive using pax-header and the contents of expected.
tarfs_pax_sparse_archive() {
	local size

	size=$(stat -f%z expected)
	printf '1\n0\n%s\n' "${size}" >file
	truncate -s 512 file
	cat expected >>file
	printf 'next\n' >next
	atf_check tar --format=ustar -cf pax.tar pax-header file next
	printf x | atf_check dd of=pax.tar bs=1 seek=156 \
	    conv=notrunc status=none
	atf_check "$(atf_get_srcdir)/tarsum" -o tarfs_pax.tar pax.tar
}

tarfs_pax_sparse_number_archive() {
	local key value

	tarfs_pax_record GNU.sparse.name sparse >pax-header
	for key in GNU.sparse.major GNU.sparse.minor GNU.sparse.realsize; do
		case "${key}" in
		GNU.sparse.major) value=1 ;;
		GNU.sparse.minor) value=0 ;;
		GNU.sparse.realsize) value=6 ;;
		esac
		if [ "${key}" = "$1" ]; then
			value="$2"
		fi
		tarfs_pax_record "${key}" "${value}" >>pax-header
	done
	tarfs_pax_sparse_archive
}

tarfs_pax_sparse_number_check() {
	local key number overflow value

	key="$1"
	number="$2"
	overflow="$3"
	for value in '' "+${number}" "-${number}" \
	    " ${number}" "${number} " "${number}x" "${overflow}"; do
		echo "Testing ${key}=${value}"
		tarfs_pax_sparse_number_archive "${key}" "${value}"
		atf_check -s not-exit:0 -e not-empty \
		    mount -rt tarfs tarfs_pax.tar "${mnt}"
	done
}

atf_test_case tarfs_pax_sparse_numbers cleanup
tarfs_pax_sparse_numbers_head() {
	atf_set "descr" "Reject invalid and overflowing numeric PAX sparse attributes"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_sparse_numbers_body() {
	tarfs_setup
	printf 'first\n' >expected

	tarfs_pax_sparse_number_archive GNU.sparse.major 1
	atf_check mount -rt tarfs tarfs_pax.tar "${mnt}"
	atf_check -o file:expected cat "${mnt}/sparse"
	atf_check -o file:next cat "${mnt}/next"
	atf_check umount "${mnt}"

	tarfs_pax_sparse_number_check GNU.sparse.major 1 18446744073709551617
	tarfs_pax_sparse_number_check GNU.sparse.minor 0 18446744073709551616
	tarfs_pax_sparse_number_check GNU.sparse.realsize 6 18446744073709551622
}
tarfs_pax_sparse_numbers_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_sparse_version cleanup
tarfs_pax_sparse_version_head() {
	atf_set "descr" "Reject unsupported PAX sparse versions"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_sparse_version_body() {
	tarfs_setup
	local key
	printf 'first\n' >expected

	for key in GNU.sparse.major GNU.sparse.minor; do
		echo "Testing ${key}=2"
		tarfs_pax_sparse_number_archive "${key}" 2
		atf_check -s not-exit:0 -e not-empty \
		    mount -rt tarfs tarfs_pax.tar "${mnt}"
	done
}
tarfs_pax_sparse_version_cleanup() {
	tarfs_cleanup
}

# Check sparse name precedence with two records in the supplied order.
# Arguments are two keyword/value pairs, "expected" must contain six bytes.
tarfs_pax_sparse_name_check() {
	echo "Testing $1 before $3"
	tarfs_pax_record GNU.sparse.major 1 >pax-header
	tarfs_pax_record GNU.sparse.minor 0 >>pax-header
	tarfs_pax_record GNU.sparse.realsize 6 >>pax-header
	tarfs_pax_record "$1" "$2" >>pax-header
	tarfs_pax_record "$3" "$4" >>pax-header
	tarfs_pax_sparse_archive
	atf_check mount -rt tarfs tarfs_pax.tar "${mnt}"
	atf_check test ! -e "${mnt}/ordinary"
	atf_check -o file:expected cat "${mnt}/sparse"
	atf_check -o file:next cat "${mnt}/next"
	atf_check umount "${mnt}"
}

atf_test_case tarfs_pax_sparse_name cleanup
tarfs_pax_sparse_name_head() {
	atf_set "descr" "GNU.sparse.name overrides path in either record order"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_sparse_name_body() {
	tarfs_setup
	printf 'first\n' >expected

	tarfs_pax_sparse_name_check path ordinary GNU.sparse.name sparse
	tarfs_pax_sparse_name_check GNU.sparse.name sparse path ordinary
}
tarfs_pax_sparse_name_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_sparse_default_minor cleanup
tarfs_pax_sparse_default_minor_head() {
	atf_set "descr" "An absent GNU.sparse.minor defaults to zero"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_sparse_default_minor_body() {
	tarfs_setup
	printf 'first\n' >expected
	tarfs_pax_record GNU.sparse.major 1 >pax-header
	tarfs_pax_record GNU.sparse.realsize 6 >>pax-header
	tarfs_pax_record GNU.sparse.name sparse >>pax-header
	tarfs_pax_sparse_archive
	atf_check mount -rt tarfs tarfs_pax.tar "${mnt}"
	atf_check -o file:expected cat "${mnt}/sparse"
	atf_check -o file:next cat "${mnt}/next"
}
tarfs_pax_sparse_default_minor_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_pax_sparse_zero_size cleanup
tarfs_pax_sparse_zero_size_head() {
	atf_set "descr" "GNU.sparse.realsize zero describes an empty file"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_pax_sparse_zero_size_body() {
	tarfs_setup
	: >expected
	tarfs_pax_record GNU.sparse.major 1 >pax-header
	tarfs_pax_record GNU.sparse.minor 0 >>pax-header
	tarfs_pax_record GNU.sparse.realsize 0 >>pax-header
	tarfs_pax_record GNU.sparse.name sparse >>pax-header
	tarfs_pax_sparse_archive
	atf_check mount -rt tarfs tarfs_pax.tar "${mnt}"
	atf_check -o inline:'0\n' stat -f%z "${mnt}/sparse"
	atf_check -o file:expected cat "${mnt}/sparse"
	atf_check -o file:next cat "${mnt}/next"
}
tarfs_pax_sparse_zero_size_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_long_names cleanup
tarfs_long_names_head() {
	atf_set "descr" "Verify that tarfs supports long file names"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_long_names_body() {
	tarfs_setup
	local a b c d e
	a="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	b="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
	c="cccccccccccccccccccccccccccccccccccccccc"
	d="dddddddddddddddddddddddddddddddddddddddd"
	e="eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"
	mkdir -p "${a}"
	touch "${a}/${b}_${c}_${d}_${e}_foo"
	ln "${a}/${b}_${c}_${d}_${e}_foo" "${a}/${b}_${c}_${d}_${e}_bar"
	ln -s "${b}_${c}_${d}_${e}_bar" "${a}/${b}_${c}_${d}_${e}_baz"
	tar -cf tarfs_long_names.tar "${a}"
	atf_check mount -rt tarfs tarfs_long_names.tar "${mnt}"
}
tarfs_long_names_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_long_paths cleanup
tarfs_long_paths_head() {
	atf_set "descr" "Verify that tarfs supports long paths"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
}
tarfs_long_paths_body() {
	tarfs_setup
	local a b c d e
	a="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	b="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
	c="cccccccccccccccccccccccccccccccccccccccc"
	d="dddddddddddddddddddddddddddddddddddddddd"
	e="eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"
	mkdir -p "${a}/${b}/${c}/${d}/${e}"
	touch "${a}/${b}/${c}/${d}/${e}/foo"
	ln "${a}/${b}/${c}/${d}/${e}/foo" "${a}/${b}/${c}/${d}/${e}/bar"
	ln -s "${b}/${c}/${d}/${e}/bar" "${a}/baz"
	tar -cf tarfs_long_paths.tar "${a}"
	atf_check mount -rt tarfs tarfs_long_paths.tar "${mnt}"
}
tarfs_long_paths_cleanup() {
	tarfs_cleanup
}

atf_test_case tarfs_git_archive cleanup
tarfs_git_archive_head() {
	atf_set "descr" "Verify that tarfs supports archives created by git"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
	atf_set "require.progs" "git"
}
tarfs_git_archive_body() {
	tarfs_setup
	mkdir foo
	echo "Hello, world!" >foo/bar
	git -C foo init --initial-branch=tarfs
	git -C foo config user.name "File System"
	git -C foo config user.email fs@freebsd.org
	git -C foo add bar
	git -C foo commit -m bar
	git -C foo archive --output=../tarfs_git_archive.tar HEAD
	atf_check mount -rt tarfs tarfs_git_archive.tar "${mnt}"
	atf_check -o file:foo/bar cat "${mnt}"/bar
}
tarfs_git_archive_cleanup() {
	tarfs_cleanup
}

tarfs_large_head() {
	local size=$(((1<<$1)-$2))
	atf_set "descr" "Test support for large files of size ${size}"
	atf_set "require.user" "root"
	atf_set "require.kmods" "tarfs"
	atf_set "timeout" "1000"
}

tarfs_large_body() {
	local size=$(((1<<$1)-$2))
	local tarball="tarfs_test.tar.zst"
	tarfs_setup
	atf_check truncate -s ${size} file
	atf_check bsdtar -cf "${tarball}" --no-read-sparse --zstd file
	atf_check mount -rt tarfs "${tarball}" "${mnt}"
	atf_check -o inline:"${size}\n" stat -f%z "${mnt}/file"
	atf_check umount "${mnt}"
}

atf_test_case tarfs_large_31_0 cleanup
tarfs_large_31_0_head() { tarfs_large_head 31 0; }
tarfs_large_31_0_body() { tarfs_large_body 31 0; }
tarfs_large_31_0_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_31_1 cleanup
tarfs_large_31_1_head() { tarfs_large_head 31 1; }
tarfs_large_31_1_body() { tarfs_large_body 31 1; }
tarfs_large_31_1_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_32_0 cleanup
tarfs_large_32_0_head() { tarfs_large_head 32 0; }
tarfs_large_32_0_body() { tarfs_large_body 32 0; }
tarfs_large_32_0_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_32_1 cleanup
tarfs_large_32_1_head() { tarfs_large_head 32 1; }
tarfs_large_32_1_body() { tarfs_large_body 32 1; }
tarfs_large_32_1_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_33_0 cleanup
tarfs_large_33_0_head() { tarfs_large_head 33 0; }
tarfs_large_33_0_body() { tarfs_large_body 33 0; }
tarfs_large_33_0_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_33_1 cleanup
tarfs_large_33_1_head() { tarfs_large_head 33 1; }
tarfs_large_33_1_body() { tarfs_large_body 33 1; }
tarfs_large_33_1_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_34_0 cleanup
tarfs_large_34_0_head() { tarfs_large_head 34 0; }
tarfs_large_34_0_body() { tarfs_large_body 34 0; }
tarfs_large_34_0_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_34_1 cleanup
tarfs_large_34_1_head() { tarfs_large_head 34 1; }
tarfs_large_34_1_body() { tarfs_large_body 34 1; }
tarfs_large_34_1_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_35_0 cleanup
tarfs_large_35_0_head() { tarfs_large_head 35 0; }
tarfs_large_35_0_body() { tarfs_large_body 35 0; }
tarfs_large_35_0_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_35_1 cleanup
tarfs_large_35_1_head() { tarfs_large_head 35 1; }
tarfs_large_35_1_body() { tarfs_large_body 35 1; }
tarfs_large_35_1_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_36_0 cleanup
tarfs_large_36_0_head() { tarfs_large_head 36 0; }
tarfs_large_36_0_body() { tarfs_large_body 36 0; }
tarfs_large_36_0_cleanup() { tarfs_cleanup; }

atf_test_case tarfs_large_36_1 cleanup
tarfs_large_36_1_head() { tarfs_large_head 36 1; }
tarfs_large_36_1_body() { tarfs_large_body 36 1; }
tarfs_large_36_1_cleanup() { tarfs_cleanup; }

atf_init_test_cases() {
	atf_add_test_case tarfs_basic
	atf_add_test_case tarfs_basic_gnu
	atf_add_test_case tarfs_notdir_device
	atf_add_test_case tarfs_notdir_device_gnu
	atf_add_test_case tarfs_notdir_dot
	atf_add_test_case tarfs_notdir_dot_gnu
	atf_add_test_case tarfs_notdir_dotdot
	atf_add_test_case tarfs_notdir_dotdot_gnu
	atf_add_test_case tarfs_notdir_file
	atf_add_test_case tarfs_notdir_file_gnu
	atf_add_test_case tarfs_emptylink
	atf_add_test_case tarfs_linktodir
	atf_add_test_case tarfs_linktononexistent
	atf_add_test_case tarfs_checksum
	atf_add_test_case tarfs_pax_binary_xattr
	atf_add_test_case tarfs_pax_numbers
	atf_add_test_case tarfs_pax_empty_path
	atf_add_test_case tarfs_pax_zero_size
	atf_add_test_case tarfs_pax_flags
	atf_add_test_case tarfs_pax_invalid_flags
	atf_add_test_case tarfs_pax_flags_override
	atf_add_test_case tarfs_pax_sparse_numbers
	atf_add_test_case tarfs_pax_sparse_version
	atf_add_test_case tarfs_pax_sparse_name
	atf_add_test_case tarfs_pax_sparse_default_minor
	atf_add_test_case tarfs_pax_sparse_zero_size
	atf_add_test_case tarfs_pax_overrides
	atf_add_test_case tarfs_pax_invalid_record
	atf_add_test_case tarfs_long_names
	atf_add_test_case tarfs_long_paths
	atf_add_test_case tarfs_git_archive

	local exp off
	for exp in 31 32 33 34 35 36; do
		for off in 0 1; do
			atf_add_test_case "tarfs_large_${exp}_${off}"
		done
	done
}

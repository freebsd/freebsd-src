#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2026 Khant Nandeesh
#

# Run a command with a file size limit so that writing its output fails.
atf_check_write_error()
{
	atf_check -s exit:2 -e match:"File too large" \
	    sh -c "trap '' XFSZ; ulimit -f 1; $1"
}

atf_test_case in_place
in_place_head()
{
	atf_set "descr" "Keep the input file if sorting in place fails"
}
in_place_body()
{
	seq 1000 >in
	cp in expected
	atf_check_write_error "sort -o in in"
	atf_check cmp expected in
}

atf_test_case stdout
stdout_head()
{
	atf_set "descr" "Report a failure to write to stdout"
}
stdout_body()
{
	seq 1000 >in
	atf_check_write_error "sort in >out"
}

atf_init_test_cases()
{
	atf_add_test_case in_place
	atf_add_test_case stdout
}

#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2026 Anubhav Shavaran
#

atf_test_case default
default_head()
{
	atf_set "descr" "Check paste without any flags"
}
default_body()
{
    printf 'a\nb\n' > f1
	printf '1\n2\n' > f2
	atf_check -o inline:"a\t1\nb\t2\n" paste f1 f2
}

atf_test_case delim
delim_head()
{
	atf_set "descr" "Check -d flag"
}
delim_body()
{
    printf 'a\nb\n' > f1
	printf '1\n2\n' > f2
	atf_check -o inline:"a,1\nb,2\n" paste -d ',' f1 f2
}

atf_test_case delim_cycle
delim_cycle_head()
{
	atf_set "descr" "Check -d flag with multiple delimiters"
}
delim_cycle_body()
{
    printf 'a\nb\n' > f1
	printf '1\n2\n' > f2
	printf 'x\ny\n' > f3
	atf_check -o inline:"a,1;x\nb,2;y\n" paste -d ',;' f1 f2 f3
}

atf_test_case escape_empty
escape_empty_head()
{
	atf_set "descr" "Check -d flag with \0"
}
escape_empty_body()
{
    printf 'a\nb\n' > f1
	printf '1\n2\n' > f2
	atf_check -o inline:"a1\nb2\n" paste -d '\0' f1 f2
}

atf_test_case serial
serial_head()
{
	atf_set "descr" "Check -s flag"
}
serial_body()
{
    printf 'a\nb\n' > f1
	printf '1\n2\n' > f2
	atf_check -o inline:"a\tb\n1\t2\n" paste -s f1 f2
}

atf_test_case no_delim
no_delim_head()
{
	atf_set "descr" "Check -d flag with no delimiter"
}
no_delim_body()
{
    printf 'a\nb\n' > f1
	atf_check -s exit:1 -e inline:"paste: no delimiters specified\n" paste -d '' f1
}

atf_test_case trailing_backslash
trailing_backslash_head()
{
	atf_set "descr" "Check -d flag with trailing backslash"
}
trailing_backslash_body()
{
    printf 'a\nb\n' > f1
	atf_check -s exit:1 -e inline:"paste: no character after backslash in delimiters\n" paste -d '\' f1
}

atf_init_test_cases()
{
	atf_add_test_case default
	atf_add_test_case delim
	atf_add_test_case delim_cycle
    atf_add_test_case escape_empty
    atf_add_test_case serial
    atf_add_test_case no_delim
    atf_add_test_case trailing_backslash
}
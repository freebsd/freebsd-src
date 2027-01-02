#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2026 Aryamann Srivastava
#

atf_test_case default_numbering
default_numbering_head()
{
	atf_set "descr" "Only non-empty body lines are numbered by default"
}
default_numbering_body()
{
	printf 'a\n\nb\n' > in
	atf_check -o inline:'     1\ta\n      \t\n     2\tb\n' nl in
}

atf_test_case stdin_input
stdin_input_head()
{
	atf_set "descr" "Read standard input with no operand or with -"
}
stdin_input_body()
{
	printf 'a\n' > in
	atf_check -o inline:'     1\ta\n' nl < in
	atf_check -o inline:'     1\ta\n' nl - < in
}

atf_test_case body_types
body_types_head()
{
	atf_set "descr" "The a, t, n and p types of -b"
}
body_types_body()
{
	printf 'foo\n\nbar\n' > in
	atf_check -o inline:'     1\tfoo\n     2\t\n     3\tbar\n' nl -b a in
	atf_check -o inline:'     1\tfoo\n      \t\n     2\tbar\n' nl -b t in
	atf_check -o inline:'      \tfoo\n      \t\n      \tbar\n' nl -b n in
	atf_check -o inline:'      \tfoo\n      \t\n     1\tbar\n' nl -b p^b in
}

atf_test_case formats
formats_head()
{
	atf_set "descr" "The ln, rn and rz formats of -n"
}
formats_body()
{
	printf 'a\n' > in
	atf_check -o inline:'1     \ta\n' nl -n ln in
	atf_check -o inline:'     1\ta\n' nl -n rn in
	atf_check -o inline:'000001\ta\n' nl -n rz in
}

atf_test_case width_and_separator
width_and_separator_head()
{
	atf_set "descr" "The -w and -s options"
}
width_and_separator_body()
{
	printf 'a\n\n' > in
	atf_check -o inline:'  1: a\n   : \n' nl -w 3 -s ': ' in
}

atf_test_case narrow_width
narrow_width_head()
{
	atf_set "descr" "A number wider than -w keeps its last digits"
}
narrow_width_body()
{
	printf 'a\nb\n' > in
	atf_check -o inline:'99\ta\n00\tb\n' nl -w 2 -v 99 in
}

atf_test_case start_and_increment
start_and_increment_head()
{
	atf_set "descr" "The -v and -i options, also with negative values"
}
start_and_increment_body()
{
	printf 'a\nb\n' > in
	atf_check -o inline:'    10\ta\n    15\tb\n' nl -v 10 -i 5 in
	atf_check -o inline:'     0\ta\n    -1\tb\n' nl -v 0 -i -1 in
}

atf_test_case blank_lines
blank_lines_head()
{
	atf_set "descr" "With -b a and -l 2, every second adjacent blank is numbered"
}
blank_lines_body()
{
	printf 'a\n\n\nb\n' > in
	atf_check -o inline:'     1\ta\n      \t\n     2\t\n     3\tb\n' \
	    nl -b a -l 2 in
}

atf_test_case sections
sections_head()
{
	atf_set "descr" "Header, body and footer use their own types and restart"
}
sections_body()
{
	printf '%s\n' '\:\:\:' 'h' '\:\:' 'b' '\:' 'f' > in
	atf_check -o inline:'      \th\n     1\tb\n      \tf\n' nl in
	atf_check -o inline:'     1\th\n     1\tb\n     1\tf\n' \
	    nl -h a -f a in
}

atf_test_case no_restart
no_restart_head()
{
	atf_set "descr" "With -p the numbering continues across sections"
}
no_restart_body()
{
	printf '%s\n' 'a' '\:\:' 'b' > in
	atf_check -o inline:'     1\ta\n     1\tb\n' nl in
	atf_check -o inline:'     1\ta\n     2\tb\n' nl -p in
}

atf_test_case delimiter
delimiter_head()
{
	atf_set "descr" "The -d option replaces one or both delimiter characters"
}
delimiter_body()
{
	printf '%s\n' 'a' '!@!@' 'b' > in
	atf_check -o inline:'     1\ta\n     1\tb\n' nl -d '!@' in
	printf '%s\n' 'a' '!:!:' 'b' > in
	atf_check -o inline:'     1\ta\n     1\tb\n' nl -d '!' in
}

atf_test_case invalid_arguments
invalid_arguments_head()
{
	atf_set "descr" "Bad option values and operands are refused"
}
invalid_arguments_body()
{
	: > in
	atf_check -s exit:1 -e match:"illegal format" nl -n xx in
	atf_check -s exit:1 -e match:"illegal body" nl -b x in
	atf_check -s exit:1 -e match:"body expr" nl -b 'p[' in
	atf_check -s exit:1 -e match:"width argument" nl -w 0 in
	atf_check -s exit:1 -e match:"invalid incr" nl -i x in
	atf_check -s exit:1 -e match:"invalid delim" nl -d abc in
	atf_check -s exit:1 -e match:"missing" nl missing
	atf_check -s exit:1 -e match:"usage" nl in in
}

atf_init_test_cases()
{
	atf_add_test_case default_numbering
	atf_add_test_case stdin_input
	atf_add_test_case body_types
	atf_add_test_case formats
	atf_add_test_case width_and_separator
	atf_add_test_case narrow_width
	atf_add_test_case start_and_increment
	atf_add_test_case blank_lines
	atf_add_test_case sections
	atf_add_test_case no_restart
	atf_add_test_case delimiter
	atf_add_test_case invalid_arguments
}

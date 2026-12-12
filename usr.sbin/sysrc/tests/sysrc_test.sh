#-
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2025 Michal Scigocki <michal.os@hotmail.com>
# Copyright (c) 2026 Devin Teske <dteske@FreeBSD.org>
#

readonly SYSRC_CONF="${PWD}/sysrc_test.conf"

#
# Usage
# NB: aligned to output of `sysrc -h`
#
SYSRC_USAGE="
Usage: sysrc [OPTIONS] {name[[+|-|.]=value] ... | -a | -A | -l | -L [name ...]}
Try \`sysrc --help' for more information.
" # END-QUOTE
SYSRC_USAGE="${SYSRC_USAGE#?}" # Trim leading NL
SYSRC_USAGE="${SYSRC_USAGE%?}" # Trim trailing NL
readonly SYSRC_USAGE

atf_test_case check_variable
check_variable_head()
{
	atf_set "descr" "Check rc variable"
}
check_variable_body()
{
	cat <<- EOF > "${SYSRC_CONF}"
		test_enable="NO"
		test_list="item1 item2"
		test2_list=""
	EOF

	atf_check -o inline:"test_enable: NO\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable
	atf_check -o inline:"test2_list: \n" \
	    sysrc -f "${SYSRC_CONF}" test2_list
	atf_check -o inline:"test_enable: NO\ntest_list: item1 item2\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable test_list
	atf_check -e inline:"sysrc: unknown variable 'noexist'\n" \
	    -s exit:1 sysrc -f "${SYSRC_CONF}" noexist
	atf_check -e inline:"sysrc: unknown variable 'noexist'\n" \
	    -s exit:1 -o inline:"test_enable: NO\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable noexist
}

atf_test_case set_variable
set_variable_head()
{
	atf_set "descr" "Set rc variable"
}
set_variable_body()
{
	# Previously unset variable
	atf_check -o inline:"test_enable:  -> YES\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable=YES
	atf_check -o inline:'test_enable="YES"\n' cat "${SYSRC_CONF}"
	# Change set variable
	atf_check -o inline:"test_enable: YES (unchanged)\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable=YES
	atf_check -o inline:"test_enable (unchanged)\n" \
	    sysrc -f "${SYSRC_CONF}" -N test_enable=YES
	atf_check -o empty \
	    sysrc -f "${SYSRC_CONF}" -qN test_enable=YES
	atf_check -o inline:'test_enable="YES"\n' cat "${SYSRC_CONF}"
	atf_check -o inline:"test_enable: YES -> NO\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable=NO
	atf_check -o inline:'test_enable="NO"\n' cat "${SYSRC_CONF}"
	# Set an empty variable
	atf_check -o inline:"test2_enable:  -> \n" \
	    sysrc -f "${SYSRC_CONF}" test2_enable=""
	atf_check -o inline:'test_enable="NO"\ntest2_enable=""\n' \
	    cat "${SYSRC_CONF}"
	# Already NULL
	atf_check -o inline:"test2_enable:  (unchanged)\n" \
	    sysrc -f "${SYSRC_CONF}" test2_enable=""
	atf_check -o inline:"test2_enable (unchanged)\n" \
	    sysrc -f "${SYSRC_CONF}" -N test2_enable=""
	atf_check -o inline:'test_enable="NO"\ntest2_enable=""\n' \
	    cat "${SYSRC_CONF}"
}

atf_test_case pin_default cleanup
pin_default_head()
{
	atf_set "descr" "Pin a defaults-only value into the target file"
}
pin_default_body()
{
	RC_DEFAULTS="${PWD}/rc_defaults.conf"
	echo 'test_enable="NO"' > "${RC_DEFAULTS}"
	export RC_DEFAULTS

	# Record the default in the target. Do not report it unchanged
	atf_check -o inline:"test_enable: NO -> NO\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable=NO
	atf_check -o inline:'test_enable="NO"\n' cat "${SYSRC_CONF}"
	# Stored outside the defaults file
	atf_check -o inline:"test_enable: NO (unchanged)\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable=NO
	atf_check -o inline:'test_enable="NO"\n' cat "${SYSRC_CONF}"
}
pin_default_cleanup()
{
	unset RC_DEFAULTS
}

atf_test_case remove_variable_x_flag
remove_variable_x_flag_head()
{
	atf_set "descr" "Remove rc variable (-x flag)"
}
remove_variable_x_flag_body()
{
	cat <<- EOF > "${SYSRC_CONF}"
		test1_enable="YES"
		test2_enable="NO"
		test3_enable=""
	EOF

	atf_check sysrc -f "${SYSRC_CONF}" -x test1_enable
	atf_check -o inline:'test2_enable="NO"\ntest3_enable=""\n' \
	    cat "${SYSRC_CONF}"
	atf_check sysrc -f "${SYSRC_CONF}" -x test2_enable test3_enable
	atf_check -o empty cat "${SYSRC_CONF}"
	atf_check -e inline:"sysrc: unknown variable 'noexist'\n"\
	    -s exit:1 sysrc -f "${SYSRC_CONF}" -x noexist
}

atf_test_case append_list
append_list_head()
{
	atf_set "descr" "Append rc variable to list"
}
append_list_body()
{
	atf_check -o inline:"test_list:  -> item1\n" \
	    sysrc -f "${SYSRC_CONF}" test_list+=item1
	atf_check -o inline:'test_list="item1"\n' cat "${SYSRC_CONF}"
	atf_check -o inline:"test_list: item1 (unchanged)\n" \
	    sysrc -f "${SYSRC_CONF}" test_list+=item1
	atf_check -o inline:"test_list (unchanged)\n" \
	    sysrc -f "${SYSRC_CONF}" -N test_list+=item1
	atf_check -o inline:'test_list="item1"\n' cat "${SYSRC_CONF}"
	atf_check -o inline:"test_list: item1 -> item1 item2\n" \
	    sysrc -f "${SYSRC_CONF}" test_list+=item2
	atf_check -o inline:'test_list="item1 item2"\n' \
	    cat "${SYSRC_CONF}"
}

atf_test_case subtract_list
subtract_list_head()
{
	atf_set "descr" "Subtract rc variable from list"
}
subtract_list_body()
{
	echo 'test_list="item1 item2"' > "${SYSRC_CONF}"

	atf_check -o inline:"test_list: item1 item2 -> item1\n" \
	    sysrc -f "${SYSRC_CONF}" test_list-=item2
	atf_check -o inline:'test_list="item1"\n' cat "${SYSRC_CONF}"
	atf_check -o inline:"test_list: item1 -> \n" \
	    sysrc -f "${SYSRC_CONF}" test_list-=item1
	atf_check -o inline:'test_list=""\n' cat "${SYSRC_CONF}"
	atf_check -o inline:"test_list:  (unchanged)\n" \
	    sysrc -f "${SYSRC_CONF}" test_list-=item3
	atf_check -o inline:'test_list=""\n' cat "${SYSRC_CONF}"

	# Subtracting a non-existant rc variable results in an empty variable
	# being created. This is by design, see sysrc(8).
	atf_check -s exit:1 grep test2_list "${SYSRC_CONF}"
	atf_check -o inline:"test2_list:  -> \n" \
	    sysrc -f "${SYSRC_CONF}" test2_list-=item1
	atf_check -o inline:'test_list=""\ntest2_list=""\n' \
	    cat "${SYSRC_CONF}"
}

atf_test_case multiple_operations
multiple_operations_head()
{
	atf_set "descr" "Check performing multiple operations on rc variables"
}
multiple_operations_body()
{
	atf_check -o inline:"test1_enable:  -> YES\ntest1_list:  -> item1\n" \
	    sysrc -f "${SYSRC_CONF}" test1_enable=YES test1_list+=item1
	atf_check -o inline:'test1_enable="YES"\ntest1_list="item1"\n' \
	    cat "${SYSRC_CONF}"

	# The trailing space on line "^test1_list:" is necessary.
	cat <<- EOF > expected
		test1_enable: YES
		test1_enable: YES -> NO
		test2_enable:  -> YES
		test1_list: item1 -> 
		test2_list:  -> item3
	EOF
	atf_check -s exit:1 -e inline:"sysrc: unknown variable 'noexist'\n" \
	    -o file:expected sysrc -f "${SYSRC_CONF}" test1_enable \
	    test1_enable=NO noexist test2_enable=YES test1_list-=item1 \
	    test2_list+=item3

	cat <<- EOF > expected
		test1_enable="NO"
		test1_list=""
		test2_enable="YES"
		test2_list="item3"
	EOF
	atf_check -o file:expected cat "${SYSRC_CONF}"
}

atf_test_case a_flag
a_flag_head()
{
	atf_set "descr" "Verify -a behavior"
}
a_flag_body()
{
	echo 'test_enable="YES"' > "${SYSRC_CONF}"

	atf_check -o inline:"test_enable: YES\n" sysrc -f "${SYSRC_CONF}" -a
}

atf_test_case A_flag cleanup
A_flag_head()
{
	atf_set "descr" "Verify -A behavior"
}
A_flag_body()
{
	RC_DEFAULTS="${PWD}/rc_defaults.conf"
	echo "rc_conf_files=\"${SYSRC_CONF}\"" > "${RC_DEFAULTS}"
	echo 'test_enable="NO"' >> "${RC_DEFAULTS}"
	echo 'test_enable="YES"' > "${SYSRC_CONF}"

	export RC_DEFAULTS

	# sysrc is coupled to the "source_rc_confs" sh(1) script function in
	# /etc/defaults/rc.conf. For this test we use a custom default
	# rc.conf file that is missing the "source_rc_confs" function, which
	# causes sysrc to print an error message. While the coupling exists,
	# we assume the error message is expected behaviour instead of just
	# ignoring the stderr output to make sure we don't ignore other error
	# messages in case of future regressions.
	atf_check -e inline:"/usr/sbin/sysrc: source_rc_confs: not found\n" \
	    -o inline:"rc_conf_files: ${SYSRC_CONF}\ntest_enable: NO\n" \
	    sysrc -A
	# Because "source_rc_confs" does not exist in our custom default
	# rc.conf file, we cannot get sysrc to load the other SYSRC_CONF file
	# to compare results. We can only verify that configuration variables
	# get read from the RC_DEFAULTS file.
}
A_flag_cleanup()
{
	unset RC_DEFAULTS
}

atf_test_case c_flag
c_flag_head()
{
	atf_set "descr" "Verify -c behavior"
}
c_flag_body()
{
	echo 'test_enable="NO"' > "${SYSRC_CONF}"
	echo 'test_list="item1 item2"' >> "${SYSRC_CONF}"

	# Test if rc variable is set
	atf_check sysrc -f "${SYSRC_CONF}" -c test_enable
	atf_check sysrc -f "${SYSRC_CONF}" -c test_list
	atf_check sysrc -f "${SYSRC_CONF}" -c test_enable test_list
	atf_check -e inline:"sysrc: unknown variable 'noexist'\n"\
	    -s exit:1 sysrc -f "${SYSRC_CONF}" -c noexist
	atf_check -e inline:"sysrc: unknown variable 'noexist'\n"\
	    -s exit:1 sysrc -f "${SYSRC_CONF}" -c test_enable noexist

	cat <<- EOF > expected_err
		sysrc: unknown variable 'noexist1'
		sysrc: unknown variable 'noexist2'
	EOF
	atf_check -e file:expected_err -s exit:1 \
	    sysrc -f "${SYSRC_CONF}" -c noexist1 noexist2

	# Test rc variable assignment
	atf_check sysrc -f "${SYSRC_CONF}" -c test_enable=NO
	atf_check -s exit:1 -e inline:"sysrc: test_enable: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c test_enable=YES
	atf_check -s exit:1 -e inline:"sysrc: noexist: not currently set\n" \
	    sysrc -f "${SYSRC_CONF}" -c noexist=YES

	# Test appending rc variables
	atf_check sysrc -f "${SYSRC_CONF}" -c test_list+=item1
	atf_check -s exit:1 -e inline:"sysrc: test_list: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c test_list+=item3
	atf_check -s exit:1 -e inline:"sysrc: noexist: not currently set\n" \
	    sysrc -f "${SYSRC_CONF}" -c noexist+=item1
	atf_check sysrc -f "${SYSRC_CONF}" -c test_enable=NO test_list+=item1
	atf_check -s exit:1 -e inline:"sysrc: test_enable: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c test_enable=YES test_list+=item1
	atf_check -s exit:1 -e inline:"sysrc: test_list: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c test_enable=NO test_list+=item3
	msg="sysrc: test_enable: value differs"
	msg="$msg\nsysrc: test_list: value differs\n"
	atf_check -s exit:1 -e inline:"$msg" \
	    sysrc -f "${SYSRC_CONF}" -c test_enable=YES test_list+=item3

	# Test subracting rc variables
	atf_check sysrc -f "${SYSRC_CONF}" -c test_list-=item3
	atf_check -s exit:1 -e inline:"sysrc: test_list: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c test_list-=item1
	atf_check -s exit:1 -e inline:"sysrc: noexist: not currently set\n" \
	    sysrc -f "${SYSRC_CONF}" -c noexist-=item1
	atf_check sysrc -f "${SYSRC_CONF}" -c test_enable=NO test_list-=item3
	atf_check -s exit:1 -e inline:"sysrc: test_enable: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c test_enable=YES test_list-=item3
	atf_check -s exit:1 -e inline:"sysrc: test_list: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c test_enable=NO test_list-=item1
	msg="sysrc: test_enable: value differs"
	msg="$msg\nsysrc: test_list: value differs\n"
	atf_check -s exit:1 -e inline:"$msg" \
	    sysrc -f "${SYSRC_CONF}" -c test_enable=YES test_list-=item1
}

atf_test_case c_flag_quoting
c_flag_quoting_head()
{
	atf_set "descr" "Verify -c compares raw assignment text"
}
c_flag_quoting_body()
{
	local msg

	# PR 299413: the expanded value is " -J 15"
	printf '%s\n' 'cron_flags="$cron_flags -J 15"' > "${SYSRC_CONF}"
	msg="sysrc: ${SYSRC_CONF}: cron_flags: already set to"
	msg="$msg \`\$cron_flags -J 15'"
	atf_check -e inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -v -c 'cron_flags=$cron_flags -J 15'
	msg="sysrc: ${SYSRC_CONF}: cron_flags: would change from"
	msg="$msg \`\$cron_flags -J 15' to \`\$cron_flags -J 16'"
	atf_check -s exit:1 -e inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -v -c 'cron_flags=$cron_flags -J 16'

	# Same raw text in the other quote forms
	printf '%s\n' "cron_flags='\$cron_flags -J 15'" > "${SYSRC_CONF}"
	atf_check sysrc -f "${SYSRC_CONF}" -c 'cron_flags=$cron_flags -J 15'
	printf '%s\n' 'cron_flags=$cron_flags\ -J\ 15' > "${SYSRC_CONF}"
	atf_check sysrc -f "${SYSRC_CONF}" -c 'cron_flags=$cron_flags -J 15'
	printf '%s\n' "cron_flags='\$cron_flags'\" -J 15\"" > "${SYSRC_CONF}"
	atf_check sysrc -f "${SYSRC_CONF}" -c 'cron_flags=$cron_flags -J 15'

	# Dollar quotes keep their quote marks
	printf '%s\n' 'cron_flags=$"%s: file not found"' > "${SYSRC_CONF}"
	msg="sysrc: ${SYSRC_CONF}: cron_flags: already set to"
	msg="$msg \`\$\"%s: file not found\"'"
	atf_check -e inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -v -c 'cron_flags=$"%s: file not found"'
	atf_check -s exit:1 -e inline:"sysrc: cron_flags: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c 'cron_flags=$%s: file not found'
	printf '%s\n' "cron_flags=\$'a\\tb'" > "${SYSRC_CONF}"
	msg="sysrc: ${SYSRC_CONF}: cron_flags: already set to"
	msg="$msg \`\$'a\\\\tb''"
	atf_check -e inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -v -c "cron_flags=\$'a\\tb'"
	atf_check -s exit:1 -e inline:"sysrc: cron_flags: value differs\n" \
	    sysrc -f "${SYSRC_CONF}" -c 'cron_flags=$a\tb'
}

atf_test_case d_flag cleanup
d_flag_head()
{
	atf_set "descr" "Verify -f behavior"
}
d_flag_body()
{
	echo 'test_enable="NO" # Test Description' > "${SYSRC_CONF}"

	export RC_DEFAULTS="${SYSRC_CONF}"

	atf_check -o inline:'test_enable: Test Description\n' \
	    sysrc -d test_enable
}
d_flag_cleanup()
{
	unset RC_DEFAULTS
}

atf_test_case f_flag
f_flag_head()
{
	atf_set "descr" "Verify -f behavior"
}
f_flag_body()
{
	local sysrc2_conf="${PWD}/sysrc2.conf"
	echo 'test_list="item1"' > "${sysrc2_conf}"
	echo 'test_enable="NO"' >> "${sysrc2_conf}"

	atf_check test ! -f "${SYSRC_CONF}"
	atf_check -e inline:"sysrc: unknown variable 'noexist'\n" \
	    -s exit:1 sysrc -f "${SYSRC_CONF}" noexist
	atf_check test ! -f "${SYSRC_CONF}"
	atf_check -o inline:"test_enable:  -> YES\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable=YES
	atf_check test -f "${SYSRC_CONF}"
	atf_check -o inline:"test_enable: YES\n" \
	    sysrc -f "${SYSRC_CONF}" test_enable
	# -f file order impacts final settings
	atf_check -o inline:"test_enable: YES\n" \
	    sysrc -f "${sysrc2_conf}" -f "${SYSRC_CONF}" test_enable
	atf_check -o inline:"test_enable: NO\n" \
	    sysrc -f "${SYSRC_CONF}" -f "${sysrc2_conf}" test_enable
	atf_check -o inline:"test_enable: YES\ntest_list: item1\n" \
	    sysrc -f "${sysrc2_conf}" -f "${SYSRC_CONF}" -a
}

atf_test_case F_flag
F_flag_head()
{
	atf_set "descr" "Verify -F behavior"
}
F_flag_body()
{
	local sysrc2_conf="${PWD}/sysrc2.conf"
	echo 'test_list="item1"' > "${sysrc2_conf}"
	echo 'test_enable="NO"' > "${SYSRC_CONF}"

	atf_check -o inline:"test_enable: ${SYSRC_CONF}\n" \
	    sysrc -f "${SYSRC_CONF}" -F test_enable
	atf_check -o inline:"test_list: ${sysrc2_conf}\n" \
	    sysrc -f "${sysrc2_conf}" -F test_list

	cat <<- EOF > expected
		test_enable: ${SYSRC_CONF}
		test_list: ${sysrc2_conf}
	EOF
	atf_check -o file:expected sysrc -f "${SYSRC_CONF}" \
	    -f ${sysrc2_conf} -F test_enable test_list
}

atf_test_case F_flag_assign
F_flag_assign_head()
{
	atf_set "descr" "Under -F, compare values and display the file"
}
F_flag_assign_body()
{
	local msg

	echo 'p="x"' > "${SYSRC_CONF}"

	# Value matches. Show the file and do not rewrite it
	atf_check -o inline:"p: ${SYSRC_CONF} (unchanged)\n" \
	    sysrc -F -f "${SYSRC_CONF}" p=x
	atf_check -o inline:'p="x"\n' cat "${SYSRC_CONF}"

	# -c compares the value, not the path
	atf_check sysrc -F -c -f "${SYSRC_CONF}" p=x
	msg="sysrc: ${SYSRC_CONF}: p: already set to \`x'"
	atf_check -e inline:"$msg\n" \
	    sysrc -F -v -c -f "${SYSRC_CONF}" p=x
	msg="sysrc: ${SYSRC_CONF}: p: would change from \`x' to \`y'"
	atf_check -s exit:1 -e inline:"$msg\n" \
	    sysrc -F -v -c -f "${SYSRC_CONF}" p=y

	# A value equal to the path is a real assignment
	msg="p: ${SYSRC_CONF} -> ${SYSRC_CONF}"
	atf_check -o inline:"$msg\n" \
	    sysrc -F -f "${SYSRC_CONF}" "p=${SYSRC_CONF}"
	atf_check -o inline:"p=\"${SYSRC_CONF}\"\n" cat "${SYSRC_CONF}"

	# Now the stored value is the path, so this is unchanged
	atf_check -o inline:"p: ${SYSRC_CONF} (unchanged)\n" \
	    sysrc -F -f "${SYSRC_CONF}" "p=${SYSRC_CONF}"
	atf_check -o inline:"p=\"${SYSRC_CONF}\"\n" cat "${SYSRC_CONF}"
}

atf_test_case rc_conf_files_glob cleanup
rc_conf_files_glob_head()
{
	atf_set "descr" "rc_conf_files globs expand for boot, -f, and RC_CONFS"
}
rc_conf_files_glob_body()
{
	local extra files

	mkdir rc.conf.d
	extra="${PWD}/rc.conf.d/extra.conf"
	printf '%s\n' 'base="from-rc"' > "${PWD}/rc.conf"
	printf '%s\n' 'gvar="from-glob"' > "$extra"

	RC_DEFAULTS="${PWD}/rc_defaults.conf"
	cat > "${RC_DEFAULTS}" << EOF
source_rc_confs() {
	local i
	for i in \${rc_conf_files}; do
		[ -r "\$i" ] && . "\$i"
	done
}
rc_conf_files="${PWD}/rc.conf ${PWD}/rc.conf.d/*.conf"
EOF
	export RC_DEFAULTS

	atf_check -o inline:"${PWD}/rc.conf\n${extra}\n" sysrc -l
	atf_check -o inline:'gvar: from-glob\n' sysrc gvar
	# -f and RC_CONFS carry the rc_conf_files value, glob included
	files=$( sysrc -nD rc_conf_files )
	atf_check -o inline:'gvar: from-glob\n' sysrc -f "$files" gvar
	atf_check -o inline:'gvar: from-glob\n' \
	    env RC_CONFS="$files" sysrc gvar
	atf_check -o inline:'gvar: from-glob -> NEW\n' sysrc gvar=NEW
	atf_check -o inline:'gvar="NEW"\n' cat "$extra"
	atf_check -o inline:'base="from-rc"\n' cat "${PWD}/rc.conf"
}
rc_conf_files_glob_cleanup()
{
	unset RC_DEFAULTS
}

atf_test_case local_startup_glob cleanup
local_startup_glob_head()
{
	atf_set "descr" "local_startup globs expand for -s and -L"
}
local_startup_glob_body()
{
	local rcd conf extra

	mkdir -p opt/foo/rc.d opt/foo/rc.conf.d/sg_svc2
	rcd="${PWD}/opt/foo/rc.d/sg_svc"
	conf="${PWD}/opt/foo/rc.conf.d/sg_svc"
	extra="${PWD}/opt/foo/rc.conf.d/sg_svc2/extra"
	printf '%s\n' '#!/bin/sh' '# PROVIDE: sg_svc' \
	    'load_rc_config sg_svc' > "$rcd"
	chmod 755 "$rcd"
	printf '%s\n' '#!/bin/sh' '# PROVIDE: sg_svc2' \
	    'load_rc_config sg_svc2' > opt/foo/rc.d/sg_svc2
	chmod 755 opt/foo/rc.d/sg_svc2
	printf '%s\n' 'sg_svc_enable="YES"' > "$conf"
	printf '%s\n' 'sg_svc2_enable="YES"' > "$extra"

	RC_DEFAULTS="${PWD}/rc_defaults.conf"
	cat > "${RC_DEFAULTS}" << EOF
source_rc_confs() {
	local i
	for i in \${rc_conf_files}; do
		[ -r "\$i" ] && . "\$i"
	done
}
rc_conf_files=/dev/null
local_startup="${PWD}/opt/*/rc.d"
EOF
	export RC_DEFAULTS

	atf_check -o inline:'sg_svc_enable: YES\n' \
	    sysrc -s sg_svc sg_svc_enable
	atf_check -o inline:"/etc/rc.conf.d/sg_svc\n${conf}\n" \
	    sysrc -L sg_svc
	atf_check -o inline:'sg_svc2_enable: YES\n' \
	    sysrc -s sg_svc2 sg_svc2_enable
	atf_check -o inline:"/etc/rc.conf.d/sg_svc2\n${extra}\n" \
	    sysrc -L sg_svc2
}
local_startup_glob_cleanup()
{
	unset RC_DEFAULTS
}

atf_test_case r_flag
r_flag_head()
{
	atf_set "descr" "Verify -r shows raw assignment text"
}
r_flag_body()
{
	local msg

	# Assignment keeps the expansion text
	msg="test_flags:  -> \$test_flags -J 15"
	atf_check -o inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -r 'test_flags=$test_flags -J 15'
	atf_check -o inline:'test_flags="$test_flags -J 15"\n' \
	    cat "${SYSRC_CONF}"

	# Query expands; -r does not
	atf_check -o inline:"test_flags:  -J 15\n" \
	    sysrc -f "${SYSRC_CONF}" test_flags
	atf_check -o inline:"test_flags: \$test_flags -J 15\n" \
	    sysrc -f "${SYSRC_CONF}" -r test_flags

	# Replace the raw text
	msg="test_flags: \$test_flags -J 15 ->"
	msg="$msg \$test_flags -J 16"
	atf_check -o inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -r 'test_flags=$test_flags -J 16'

	# Append to the raw text
	msg="test_flags: \$test_flags -J 16 ->"
	msg="$msg \$test_flags -J 16 extra"
	atf_check -o inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -r test_flags+=extra
	atf_check -o inline:'test_flags="$test_flags -J 16 extra"\n' \
	    cat "${SYSRC_CONF}"

	# Appending a token already present does not duplicate it
	msg="test_flags: \$test_flags -J 16 extra (unchanged)"
	atf_check -o inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -r test_flags+=extra

	# Subtract a token; the unexpanded name stays
	msg="test_flags: \$test_flags -J 16 extra ->"
	msg="$msg \$test_flags -J 16"
	atf_check -o inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -r test_flags-=extra

	# Drop $test_flags. A leading word keeps the space delimiter
	msg="test_flags: \$test_flags -J 16 -> -J 16"
	atf_check -o inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -r 'test_flags-=x $test_flags'
	atf_check -o inline:'test_flags="-J 16"\n' cat "${SYSRC_CONF}"
}

atf_test_case strappend
strappend_head()
{
	atf_set "descr" "String-append with .= inserts a space"
}
strappend_body()
{
	local msg

	# NULL value: no leading space
	atf_check -o inline:'cron_flags:  -> -J 15\n' \
	    sysrc -f "${SYSRC_CONF}" 'cron_flags.=-J 15'
	atf_check -o inline:'cron_flags="-J 15"\n' cat "${SYSRC_CONF}"

	printf '%s\n' 'cron_flags="$cron_flags"' > "${SYSRC_CONF}"

	# A space is inserted. The text is not scanned for a delimiter
	msg='cron_flags: $cron_flags -> $cron_flags -J 15'
	atf_check -o inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" 'cron_flags.=-J 15'
	atf_check -o inline:'cron_flags="$cron_flags -J 15"\n' \
	    cat "${SYSRC_CONF}"

	# A second append adds the text again, with another space
	msg='cron_flags: $cron_flags -J 15 ->'
	msg="$msg "'$cron_flags -J 15 -J 15'
	atf_check -o inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" 'cron_flags.=-J 15'

	# -c reports the result and does not write
	printf '%s\n' 'cron_flags="$cron_flags"' > "${SYSRC_CONF}"
	msg="sysrc: ${SYSRC_CONF}: cron_flags: would change from"
	msg="$msg \`\$cron_flags' to \`\$cron_flags -J 15'"
	atf_check -s exit:1 -e inline:"$msg\n" \
	    sysrc -f "${SYSRC_CONF}" -v -c 'cron_flags.=-J 15'
	atf_check -o inline:'cron_flags="$cron_flags"\n' \
	    cat "${SYSRC_CONF}"

	# A comma stays text. .= does not take it as a delimiter
	printf '%s\n' 'foo="bar"' > "${SYSRC_CONF}"
	atf_check -o inline:'foo: bar -> bar ,extra\n' \
	    sysrc -f "${SYSRC_CONF}" 'foo.=,extra'
	atf_check -o inline:'foo="bar ,extra"\n' cat "${SYSRC_CONF}"

	# += is still an exclusive list: -J is present, 15 is not
	printf '%s\n' 'cron_flags="-J 10"' > "${SYSRC_CONF}"
	atf_check -o inline:'cron_flags: -J 10 -> -J 10 15\n' \
	    sysrc -f "${SYSRC_CONF}" 'cron_flags+=-J 15'
}

atf_test_case set_variable_newline
set_variable_newline_head()
{
	atf_set "descr" "Assignment values may contain a newline"
}
set_variable_newline_body()
{
	local val

	printf '%s\n' 'test_enable="NO"' 'others_enable="YES"' > "${SYSRC_CONF}"
	val=$(printf 'YES\nNOX')
	val="${val%X}"

	atf_check -o inline:"test_enable: NO -> YES
NO
" sysrc -f "${SYSRC_CONF}" "test_enable=$val"

	printf '%s\n' 'test_enable="YES' 'NO"' 'others_enable="YES"' > expected
	atf_check -o file:expected cat "${SYSRC_CONF}"

	atf_check -o inline:"YES
NO
" sysrc -f "${SYSRC_CONF}" -nr test_enable

	# A new variable is appended. The neighbor stays.
	printf '%s\n' 'keep=1' > "${SYSRC_CONF}"
	atf_check -o inline:"fresh:  -> YES
NO
" sysrc -f "${SYSRC_CONF}" "fresh=$val"
	printf '%s\n' 'keep=1' 'fresh="YES' 'NO"' > expected
	atf_check -o file:expected cat "${SYSRC_CONF}"

	# A quote that would break the string does not replace the file
	printf '%s\n' 'test_enable="YES' 'NO"' 'others_enable="YES"' \
	    > "${SYSRC_CONF}"
	cp "${SYSRC_CONF}" saved
	val=$(printf 'YE"S\nNOX')
	val="${val%X}"
	atf_check -s exit:1 -e match:"syntax errors" \
	    sysrc -f "${SYSRC_CONF}" "test_enable=$val"
	atf_check -o file:saved cat "${SYSRC_CONF}"
}

atf_test_case set_variable_backslash
set_variable_backslash_head()
{
	atf_set "descr" "A value ending in a backslash can be replaced"
}
set_variable_backslash_body()
{
	# "C:\\" stores the value C:\ and the closer is not escaped
	printf '%s\n' 'bar="C:\\"' 'keep=1' > "${SYSRC_CONF}"
	atf_check -o inline:'bar: C:\ -> NEW\n' \
	    sysrc -f "${SYSRC_CONF}" bar=NEW
	printf '%s\n' 'bar="NEW"' 'keep=1' > expected
	atf_check -o file:expected cat "${SYSRC_CONF}"

	# A later value ending in a backslash belongs to that later name
	printf '%s\n' 'aa="old"' 'bb="C:\\"' > "${SYSRC_CONF}"
	atf_check -o inline:'aa: old -> NEW\n' \
	    sysrc -f "${SYSRC_CONF}" aa=NEW
	printf '%s\n' 'aa="NEW"' 'bb="C:\\"' > expected
	atf_check -o file:expected cat "${SYSRC_CONF}"
}

# Populate root with sh(1) and the tools a sysrc assignment executes,
# plus the shared libraries those programs need.
sysrc_mkroot()
{
	local root="$1"
	local name path lib

	shift # root
	atf_check mkdir -p "$root/bin" "$root/tmp" "$root/etc" \
		"$root/libexec"
	atf_check chmod 1777 "$root/tmp"
	atf_check cp /libexec/ld-elf.so.1 "$root/libexec/ld-elf.so.1"
	for name in "$@"; do
		path=$( command -v "$name" ) || atf_fail "$name not found"
		atf_check mkdir -p "$root${path%/*}"
		atf_check cp "$path" "$root$path"
		for lib in $( ldd -f '%p\n' "$path" | grep '^/' ); do
			atf_check mkdir -p "$root${lib%/*}"
			atf_check cp "$lib" "$root$lib"
		done
	done
}

# A user that exists only in this root's password database.
sysrc_mkuser()
{
	local root="$1" name="$2" uid="$3"

	printf '%s\n' "$name:*:$uid:$uid::0:0:sysrc test:/tmp:/bin/sh" \
		> "$root/etc/master.passwd"
	atf_check chmod 600 "$root/etc/master.passwd"
	printf '%s\n' "$name:*:$uid:" > "$root/etc/group"
	atf_check cp /etc/login.conf "$root/etc/login.conf"
	atf_check pwd_mkdb -d "$root/etc" "$root/etc/master.passwd"
}

sysrc_jail_cleanup()
{
	local name

	[ -f jail.name ] || return 0
	name=$( cat jail.name )
	# jail -r drops the prison and leaves mount.devfs mounted
	jls -j "$name" > /dev/null 2>&1 && jail -r "$name"
	sysrc_dev_cleanup
}

# The re-exec redirects to /dev/null. A chroot has no devfs of its own
sysrc_mount_dev()
{
	local root="$1"

	atf_check mkdir -p "$root/dev"
	printf '%s\n' "$root/dev" > dev.mount
	atf_check mount -t devfs devfs "$root/dev"
}

sysrc_dev_cleanup()
{
	local mnt

	[ -f dev.mount ] || return 0
	mnt=$( cat dev.mount )
	mount -t devfs | grep -F " on $mnt (" > /dev/null 2>&1 || return 0
	umount "$mnt"
}

sysrc_mkrc()
{
	local root="$1"

	# This path must not exist on the host, or -E cannot tell the two apart
	[ -e /etc/rc.conf.extra ] &&
		atf_skip "host has /etc/rc.conf.extra"
	atf_check mkdir -p "$root/etc/defaults" \
		"$root/opt/svc/rc.d" "$root/opt/svc/rc.conf.d"
	cat > "$root/etc/defaults/rc.conf" << EOF
source_rc_confs() {
	local i
	for i in \${rc_conf_files}; do
		[ -r "\$i" ] && . "\$i"
	done
}
rc_conf_files="/etc/rc.conf /etc/rc.conf.extra"
local_startup="/opt/svc/rc.d"
EOF
	printf '%s\n' 'base_enable="YES"' > "$root/etc/rc.conf"
	printf '%s\n' 'jailonly_enable="YES"' \
		> "$root/etc/rc.conf.extra"
	printf '%s\n' '#!/bin/sh' 'load_rc_config cron' \
		> "$root/opt/svc/rc.d/cron"
	atf_check chmod 755 "$root/opt/svc/rc.d/cron"
	printf '%s\n' 'cron_jailonly="YES"' \
		> "$root/opt/svc/rc.conf.d/cron"
}

atf_test_case u_flag_chroot cleanup
u_flag_chroot_head()
{
	atf_set "descr" "-u drops to the host user under chroot"
	atf_set "require.user" "root"
}
u_flag_chroot_body()
{
	local root="$PWD/root"

	sysrc_mkroot "$root" sh awk grep mktemp mv chmod chown stat
	sysrc_mount_dev "$root"
	printf '%s\n' 'test_enable="NO"' > "$root/etc/rc.conf"
	# rename(2) needs a writable directory, not only a writable file
	atf_check chown nobody:nobody "$root/etc" "$root/etc/rc.conf"

	# -U is the jail database. chroot has no equivalent
	printf '%s\n' \
		"sysrc: -U requires a running jail (use \`-j jail')" \
		> denied
	atf_check -s exit:1 -e file:denied \
		sysrc -U nobody -R "$root" -f /etc/rc.conf test_enable=YES
	atf_check -o inline:'test_enable="NO"\n' cat "$root/etc/rc.conf"

	atf_check -o inline:"test_enable: NO -> YES\n" \
		sysrc -u nobody -R "$root" -f /etc/rc.conf test_enable=YES
	atf_check -o inline:'test_enable="YES"\n' cat "$root/etc/rc.conf"

	# 660 root:wheel is writable while gid 0 or wheel remains
	printf '%s\n' 'test_enable="YES"' > "$root/etc/rc.conf"
	atf_check chown root:wheel "$root/etc/rc.conf"
	atf_check chmod 660 "$root/etc/rc.conf"
	printf '%s\n' "/bin/sh: cannot open /etc/rc.conf: Permission denied" \
		> denied
	printf '%s\n' "sh: Exiting due to previous syntax errors" >> denied
	atf_check -s exit:1 -e file:denied \
		sysrc -u nobody -R "$root" -f /etc/rc.conf test_enable=NO
	atf_check -o inline:'test_enable="YES"\n' cat "$root/etc/rc.conf"

	# The re-exec is piped into sh, so the program name is sh
	# Readable so sh -n runs; not writable, so the assignment is refused
	printf '%s\n' 'test_enable="NO"' > "$root/etc/rc.conf"
	atf_check chown root:wheel "$root/etc/rc.conf"
	atf_check chmod 644 "$root/etc/rc.conf"
	printf '%s\n' "sh: cannot create /etc/rc.conf: Permission denied" \
		> denied
	atf_check -s exit:1 -e file:denied \
		sysrc -u nobody -R "$root" -f /etc/rc.conf test_enable=YES
	atf_check -o inline:'test_enable="NO"\n' cat "$root/etc/rc.conf"
}
u_flag_chroot_cleanup()
{
	sysrc_dev_cleanup
}

atf_test_case u_flag_jail cleanup
u_flag_jail_head()
{
	atf_set "descr" "-u drops to the host user under jexec"
	atf_set "require.user" "root"
}
u_flag_jail_body()
{
	local root="$PWD/root" name="sysrc_u_$$"

	# A nested jail cannot be created here
	[ "$( sysctl -n security.jail.jailed )" = 0 ] ||
		atf_skip "cannot create a jail from inside a jail"
	sysrc_mkroot "$root" sh awk grep mktemp mv chmod chown stat
	printf '%s\n' 'test_enable="NO"' > "$root/etc/rc.conf"
	# rename(2) needs a writable directory, not only a writable file
	atf_check chown nobody:nobody "$root/etc" "$root/etc/rc.conf"
	printf '%s\n' "$name" > jail.name
	atf_check mkdir -p "$root/dev"
	printf '%s\n' "$root/dev" > dev.mount
	atf_check -o ignore jail -c name="$name" path="$root" \
		host.hostname="$name" ip4=disable ip6=disable \
		mount.devfs persist
	atf_check -o inline:"test_enable: NO -> YES\n" \
		sysrc -u nobody -j "$name" -f /etc/rc.conf test_enable=YES
	atf_check -o inline:'test_enable="YES"\n' cat "$root/etc/rc.conf"

	# Readable so sh -n runs; not writable, so the assignment is refused
	printf '%s\n' 'test_enable="NO"' > "$root/etc/rc.conf"
	atf_check chown root:wheel "$root/etc/rc.conf"
	atf_check chmod 644 "$root/etc/rc.conf"
	printf '%s\n' "sh: cannot create /etc/rc.conf: Permission denied" \
		> denied
	atf_check -s exit:1 -e file:denied \
		sysrc -u nobody -j "$name" -f /etc/rc.conf test_enable=YES
	atf_check -o inline:'test_enable="NO"\n' cat "$root/etc/rc.conf"
}
u_flag_jail_cleanup()
{
	sysrc_jail_cleanup
}

atf_test_case U_flag_jail cleanup
U_flag_jail_head()
{
	atf_set "descr" "-U uses the jail password database"
	atf_set "require.user" "root"
}
U_flag_jail_body()
{
	local root="$PWD/root" name="sysrc_U_$$" user="sysrctest"

	# A nested jail cannot be created here
	[ "$( sysctl -n security.jail.jailed )" = 0 ] ||
		atf_skip "cannot create a jail from inside a jail"
	id "$user" > /dev/null 2>&1 &&
		atf_skip "$user exists on the host"
	sysrc_mkroot "$root" sh awk grep mktemp mv chmod chown stat
	sysrc_mkuser "$root" "$user" 9999
	printf '%s\n' 'test_enable="NO"' > "$root/etc/rc.conf"
	# rename(2) needs a writable directory, not only a writable file
	atf_check chown 9999:9999 "$root/etc" "$root/etc/rc.conf"
	printf '%s\n' "$name" > jail.name
	atf_check mkdir -p "$root/dev"
	printf '%s\n' "$root/dev" > dev.mount
	atf_check -o ignore jail -c name="$name" path="$root" \
		host.hostname="$name" ip4=disable ip6=disable \
		mount.devfs persist

	# -u is the host database. This name is not in it
	printf '%s\n' "jexec: $user: no such user" > denied
	atf_check -s exit:1 -e file:denied \
		sysrc -u "$user" -j "$name" -f /etc/rc.conf test_enable=YES
	atf_check -o inline:'test_enable="NO"\n' cat "$root/etc/rc.conf"

	atf_check -o inline:"test_enable: NO -> YES\n" \
		sysrc -U "$user" -j "$name" -f /etc/rc.conf test_enable=YES
	atf_check -o inline:'test_enable="YES"\n' cat "$root/etc/rc.conf"
}
U_flag_jail_cleanup()
{
	sysrc_jail_cleanup
}

atf_test_case list_user_flags
list_user_flags_head()
{
	atf_set "descr" "-u/-U with -l/-L fail before listing"
}
list_user_flags_body()
{
	local msg

	msg="sysrc: -u and -U are mutually exclusive"
	printf '%s\n' "$msg" "$SYSRC_USAGE" > err
	atf_check -s exit:1 -o empty -e file:err sysrc -u a -U b -L

	msg="sysrc: -u requires -j or -R"
	printf '%s\n' "$msg" "$SYSRC_USAGE" > err
	atf_check -s exit:1 -o empty -e file:err sysrc -u nobody -l

	msg="sysrc: -U requires -j"
	printf '%s\n' "$msg" "$SYSRC_USAGE" > err
	atf_check -s exit:1 -o empty -e file:err sysrc -U nobody -L
	# Missing jail must not fall through to a host listing
	atf_check -s not-exit:0 -o empty -e ignore \
		sysrc -U nobody -j "sysrc_nosuch_$$" -L
}

atf_test_case rootdir_target_files cleanup
rootdir_target_files_head()
{
	atf_set "descr" "-R applies -l/-L/-s/-E inside the root"
	atf_set "require.user" "root"
}
rootdir_target_files_body()
{
	local root="$PWD/root"

	sysrc_mkroot "$root" sh awk grep mktemp mv chmod chown stat
	sysrc_mount_dev "$root"
	sysrc_mkrc "$root"
	# Host cron makes the old -s path forward the host file list
	[ -x /etc/rc.d/cron ] || atf_skip "host has no /etc/rc.d/cron"

	atf_check -o inline:"/etc/rc.conf\n/etc/rc.conf.extra\n" \
		sysrc -R "$root" -l
	atf_check -o inline:"jailonly_enable: YES\n" \
		sysrc -R "$root" -E jailonly_enable
	atf_check -o inline:"cron_jailonly: YES\n" \
		sysrc -R "$root" -s cron cron_jailonly
	atf_check \
		-o inline:"/etc/rc.conf.d/cron\n/opt/svc/rc.conf.d/cron\n" \
		sysrc -R "$root" -L cron

	# -u drops before -l; nobody cannot read the defaults file
	atf_check chmod 600 "$root/etc/defaults/rc.conf"
	atf_check -o empty -e empty sysrc -u nobody -R "$root" -l
	atf_check -o inline:"/etc/rc.conf\n/etc/rc.conf.extra\n" \
		sysrc -R "$root" -l

	# Without -E the taint check runs sh -n on each rc file
	printf '%s\n' 'foo="' > "$root/etc/rc.conf.extra"
	atf_check -s exit:1 -e match:"syntax errors" \
		sysrc -R "$root" base_enable
}
rootdir_target_files_cleanup()
{
	sysrc_dev_cleanup
}

atf_test_case jail_rc_files cleanup
jail_rc_files_head()
{
	atf_set "descr" "-j -l and -j -E read the jail's rc files"
	atf_set "require.user" "root"
}
jail_rc_files_body()
{
	local root="$PWD/root" name="sysrc_l_$$"

	# A nested jail cannot be created here
	[ "$( sysctl -n security.jail.jailed )" = 0 ] ||
		atf_skip "cannot create a jail from inside a jail"
	sysrc_mkroot "$root" sh awk grep mktemp mv chmod chown stat
	sysrc_mkrc "$root"
	printf '%s\n' "$name" > jail.name
	atf_check mkdir -p "$root/dev"
	printf '%s\n' "$root/dev" > dev.mount
	atf_check -o ignore jail -c name="$name" path="$root" \
		host.hostname="$name" ip4=disable ip6=disable \
		mount.devfs persist
	atf_check -o inline:"/etc/rc.conf\n/etc/rc.conf.extra\n" \
		sysrc -j "$name" -l
	atf_check -o inline:"jailonly_enable: YES\n" \
		sysrc -j "$name" -E jailonly_enable
	# -D must survive re-exec; a trailing -f '' would clear it
	atf_check -o inline:"/etc/defaults/rc.conf\n" \
		sysrc -j "$name" -D -l
}
jail_rc_files_cleanup()
{
	sysrc_jail_cleanup
}

atf_test_case rootdir_reexec_args cleanup
rootdir_reexec_args_head()
{
	atf_set "descr" "-R keeps -D and the whitespace in re-exec arguments"
	atf_set "require.user" "root"
}
rootdir_reexec_args_body()
{
	local root="$PWD/root"

	# A new name in an existing file runs wc -l
	sysrc_mkroot "$root" sh awk grep mktemp mv chmod chown stat wc
	sysrc_mount_dev "$root"
	sysrc_mkrc "$root"

	# -D must not be cleared by a forwarded -f ''
	atf_check -o inline:"/etc/defaults/rc.conf\n" \
		sysrc -R "$root" -D -l
	atf_check -o match:"base_enable: YES" sysrc -R "$root" -a
	atf_check -o empty -e empty sysrc -R "$root" -a -D -s cron

	# Runs of spaces, a tab, a newline, and a bare star
	atf_check -o inline:'spaces:  -> a   b\n' \
		sysrc -R "$root" -f /tmp/ws.conf 'spaces=a   b'
	atf_check -o inline:'a   b\n' \
		sysrc -R "$root" -f /tmp/ws.conf -nr spaces

	local val
	val=$( printf 'a\tb' )
	atf_check -o inline:"spaces: a   b -> ${val}\n" \
		sysrc -R "$root" -f /tmp/ws.conf "spaces=$val"
	atf_check -o inline:"${val}\n" \
		sysrc -R "$root" -f /tmp/ws.conf -nr spaces

	local nl
	nl=$( printf 'YES\nNOX' )
	nl="${nl%X}"
	atf_check -o inline:"spaces: ${val} -> ${nl}
" sysrc -R "$root" -f /tmp/ws.conf "spaces=$nl"
	atf_check -o inline:"${nl}\n" \
		sysrc -R "$root" -f /tmp/ws.conf -nr spaces

	atf_check -o inline:'star:  -> a * b\n' \
		sysrc -R "$root" -f /tmp/ws.conf 'star=a * b'
	atf_check -o inline:'a * b\n' \
		sysrc -R "$root" -f /tmp/ws.conf -nr star
}
rootdir_reexec_args_cleanup()
{
	sysrc_dev_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case check_variable
	atf_add_test_case set_variable
	atf_add_test_case pin_default
	atf_add_test_case set_variable_newline
	atf_add_test_case set_variable_backslash
	atf_add_test_case remove_variable_x_flag
	atf_add_test_case append_list
	atf_add_test_case strappend
	atf_add_test_case subtract_list
	atf_add_test_case multiple_operations
	atf_add_test_case a_flag
	atf_add_test_case A_flag
	atf_add_test_case c_flag
	atf_add_test_case c_flag_quoting
	atf_add_test_case d_flag
	atf_add_test_case f_flag
	atf_add_test_case F_flag
	atf_add_test_case F_flag_assign
	atf_add_test_case rc_conf_files_glob
	atf_add_test_case local_startup_glob
	atf_add_test_case r_flag
	atf_add_test_case u_flag_chroot
	atf_add_test_case u_flag_jail
	atf_add_test_case U_flag_jail
	atf_add_test_case list_user_flags
	atf_add_test_case rootdir_target_files
	atf_add_test_case jail_rc_files
	atf_add_test_case rootdir_reexec_args
}

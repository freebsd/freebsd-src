#-
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2026 Devin Teske <dteske@FreeBSD.org>
#
#
# service(8) enable, disable, and delete when the rc.d filename and the
# script's name differ. The assignment lives in rc.conf.d/$name.
# Decoy files exist, including an empty one named by a second
# load_rc_config, so delete is wrong if it trusts the exit status of
# "sysrc -Fif" for an rcvar that has a default.
#
# RC_DEFAULTS points at this case's own defaults, so sysrc never reads
# or writes the running system's rc.conf files.
#

# svcrc_rcsubr
#	rc.subr beside this file, else /etc/rc.subr
svcrc_rcsubr()
{
	local src

	src=$( atf_get_srcdir )
	if [ -r "$src/../rc.subr" ]; then
		echo "$src/../rc.subr"
		return
	fi
	echo /etc/rc.subr
}

# svcrc_setup
#	Private rc.d tree for one case
svcrc_setup()
{
	local d="$PWD/fixture"
	local script="$d/rc.d/svcrc_widget"
	local rcsubr

	rcsubr=$( svcrc_rcsubr )
	mkdir -p "$d/rc.d" "$d/rc.conf.d" "$d/etc" ||
		atf_fail "cannot create $d"

	cat > "$d/defaults.conf" <<EOF
rc_conf_files="$d/etc/rc.conf $d/etc/rc.conf.local"
local_startup="$d/rc.d"
svcrc_gadget_enable="NO"
EOF
	printf 'unrelated="YES"\n' > "$d/etc/rc.conf"
	printf 'also_unrelated="YES"\n' > "$d/etc/rc.conf.local"
	printf 'widget_enable="YES"\n' > "$d/rc.conf.d/svcrc_widget"
	printf 'svcrc_gadget_enable="YES"\n' > "$d/rc.conf.d/svcrc_gadget"
	:> "$d/rc.conf.d/svcrc_empty"

	cat > "$script" <<EOF
#!/bin/sh
. "$rcsubr"

name="svcrc_gadget"
rcvar="svcrc_gadget_enable"
load_rc_config \$name
load_rc_config svcrc_empty
service_delete_empty="\${SVCRC_DELETE_EMPTY:-NO}"
svcrc_gadget_enable="YES"
run_rc_command "\$1"
EOF
	chmod 755 "$script"

	svcrc_script="$script"
	svcrc_gadget="$d/rc.conf.d/svcrc_gadget"
	svcrc_widget_conf="$d/rc.conf.d/svcrc_widget"
	svcrc_empty="$d/rc.conf.d/svcrc_empty"
	svcrc_rcconf="$d/etc/rc.conf"
	svcrc_local="$d/etc/rc.conf.local"
	RC_DEFAULTS="$d/defaults.conf"
	export RC_DEFAULTS
}

# svcrc_decoys
#	Files that do not hold the variable stay as setup wrote them
svcrc_decoys()
{
	atf_check -o inline:'unrelated="YES"\n' cat "$svcrc_rcconf"
	atf_check -o inline:'also_unrelated="YES"\n' cat "$svcrc_local"
	atf_check -o inline:'widget_enable="YES"\n' cat "$svcrc_widget_conf"
	atf_check test -f "$svcrc_empty"
	atf_check test ! -s "$svcrc_empty"
}

svcrc_head()
{
	atf_set "require.progs" "sysrc"
}

atf_test_case delete_name_file
delete_name_file_head()
{
	svcrc_head
	atf_set "descr" "delete removes only rc.conf.d/name"
}
delete_name_file_body()
{
	svcrc_setup
	atf_check -s exit:0 -e empty \
		-o inline:"svcrc_gadget_enable deleted in $svcrc_gadget\n" \
		"$svcrc_script" delete
	atf_check -o empty cat "$svcrc_gadget"
	svcrc_decoys

	# Nothing left to remove, and no "deleted in" line
	atf_check -s exit:0 -e empty -o empty "$svcrc_script" delete
	atf_check -o empty cat "$svcrc_gadget"
	svcrc_decoys
}

atf_test_case enable_name_file
enable_name_file_head()
{
	svcrc_head
	atf_set "descr" "enable rewrites rc.conf.d/name"
}
enable_name_file_body()
{
	svcrc_setup
	printf 'svcrc_gadget_enable="NO"\n' > "$svcrc_gadget"
	atf_check -s exit:0 -e empty \
		-o inline:"svcrc_gadget enabled in $svcrc_gadget\n" \
		"$svcrc_script" enable
	atf_check -o inline:'svcrc_gadget_enable="YES"\n' cat "$svcrc_gadget"
	svcrc_decoys
}

atf_test_case disable_name_file
disable_name_file_head()
{
	svcrc_head
	atf_set "descr" "disable rewrites rc.conf.d/name"
}
disable_name_file_body()
{
	svcrc_setup
	atf_check -s exit:0 -e empty \
		-o inline:"svcrc_gadget disabled in $svcrc_gadget\n" \
		"$svcrc_script" disable
	atf_check -o inline:'svcrc_gadget_enable="NO"\n' cat "$svcrc_gadget"
	svcrc_decoys
}

atf_test_case delete_empty_name_file
delete_empty_name_file_head()
{
	svcrc_head
	atf_set "descr" "service_delete_empty removes only the emptied file"
}
delete_empty_name_file_body()
{
	svcrc_setup
	SVCRC_DELETE_EMPTY=YES
	export SVCRC_DELETE_EMPTY
	printf '%s\n' \
		"svcrc_gadget_enable deleted in $svcrc_gadget" \
		"Empty file $svcrc_gadget removed" > expected
	atf_check -s exit:0 -e empty -o file:expected \
		"$svcrc_script" delete
	[ -e "$svcrc_gadget" ] &&
		atf_fail "rc.conf.d/name was not removed"
	svcrc_decoys
}

atf_init_test_cases()
{
	atf_add_test_case delete_name_file
	atf_add_test_case enable_name_file
	atf_add_test_case disable_name_file
	atf_add_test_case delete_empty_name_file
}

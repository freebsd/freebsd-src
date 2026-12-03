#
# Copyright (c) 2026 Devin Teske <dteske@FreeBSD.org>
#
# SPDX-License-Identifier: BSD-2-Clause
#

#
# Time geom lookups against /usr/share/bsdconfig/geom.subr.
# A sysctl(8) shim serves the mesh, so an old geom.subr and the
# indexed one see the same input. Replace geom.subr and run the
# test again. The lookup seconds are on stdout. kyua test also
# prints each case's wall time, which tracks the lookups.
#
# lookups_* times f_geom_find_by id. name_lookups_* times
# f_geom_find by DEV name. The name map makes that a cache hit.
# Without the map it is the walk f_device_probe_geom makes for
# gpt/*, gptid/*, .eli, and .nop. name_chars checks names that
# are not shell identifiers.
#

SHARE=/usr/share/bsdconfig

#
# Id bases. Decimal values of the hex bases in the mesh:
#   65536 DEV geom, 131072 consumer, 196608 DISK geom, 262144 provider
#
DEV_GEOM_BASE=65536
CONSUMER_BASE=131072
DISK_GEOM_BASE=196608
PROVIDER_BASE=262144

# xid $base $n
#
# Print 0x-prefixed hex for $base + $n
#
xid()
{
	printf "0x%x\n" $(( $1 + $2 ))
}

# mesh_write $file $n
#
# Write N disks, DEV class first, so provider refs point forward
#
mesh_write()
{
	local file="$1" n="$2"
	local i id_devgeom id_cons id_diskgeom id_prov

	: > "$file"
	provider_ids=
	printf "%s\n" "<mesh>" "<class id=\"0x10\">" \
		"<name>DEV</name>" >> "$file"
	i=1
	while [ "$i" -le "$n" ]; do
		id_devgeom=$( xid $DEV_GEOM_BASE "$i" )
		id_cons=$( xid $CONSUMER_BASE "$i" )
		id_prov=$( xid $PROVIDER_BASE "$i" )
		provider_ids="$provider_ids $id_prov"
		printf "%s\n" \
			"<geom id=\"$id_devgeom\">" \
			"<name>ada$(( $i - 1 ))</name>" \
			"<consumer id=\"$id_cons\">" \
			"<provider ref=\"$id_prov\"/>" \
			"</consumer>" \
			"</geom>" >> "$file"
		i=$(( $i + 1 ))
	done
	printf "%s\n" "</class>" "<class id=\"0x20\">" \
		"<name>DISK</name>" >> "$file"
	i=1
	while [ "$i" -le "$n" ]; do
		id_diskgeom=$( xid $DISK_GEOM_BASE "$i" )
		id_prov=$( xid $PROVIDER_BASE "$i" )
		printf "%s\n" \
			"<geom id=\"$id_diskgeom\">" \
			"<name>ada$(( $i - 1 ))</name>" \
			"<provider id=\"$id_prov\">" \
			"<name>ada$(( $i - 1 ))</name>" \
			"<mediasize>512</mediasize>" \
			"</provider>" \
			"</geom>" >> "$file"
		i=$(( $i + 1 ))
	done
	printf "%s\n" "</class>" "</mesh>" >> "$file"
	provider_ids=${provider_ids# }
}

install_sysctl_shim()
{
	mkdir -p bin || exit
	cat > bin/sysctl <<'EOF' || exit
#!/bin/sh
if [ "$1" = -n ] && [ "$2" = kern.geom.confxml ]; then
	cat "$GEOM_MESH" || exit
	exit 0
fi
exec /sbin/sysctl "$@"
EOF
	chmod +x bin/sysctl || exit
	PATH=$( pwd )/bin:$PATH
	export PATH
}

prepare()
{
	[ -f "$SHARE/geom.subr" ] || atf_skip "no $SHARE/geom.subr"
	DEBUG_SELF_INITIALIZE=0
	GEOM_SELF_SCAN_ALL=0
	nonInteractive=1
	install_sysctl_shim
	. "$SHARE/geom.subr" || atf_fail "load geom.subr"
}

check_providers()
{
	local id struct got

	for id in $provider_ids; do
		struct=
		f_geom_find_by id "$id" provider struct ||
			atf_fail "provider $id not found"
		got=
		$struct get id got || atf_fail "$struct has no id"
		[ "$got" = "$id" ] ||
			atf_fail "provider $id is [$got]"
	done
}

# check_names $n
#
# Resolve every DEV geom by name
#
check_names()
{
	local n="$1"
	local i name id struct got

	i=1
	while [ "$i" -le "$n" ]; do
		name=ada$(( $i - 1 ))
		id=$( xid $DEV_GEOM_BASE "$i" )
		struct=
		f_geom_find "$name" $GEOM_CLASS_DEV struct ||
			atf_fail "geom $name not found"
		got=
		$struct get id got || atf_fail "$struct has no id"
		[ "$got" = "$id" ] ||
			atf_fail "geom $name id is [$got]"
		i=$(( $i + 1 ))
	done
}

# time_lookups $n $kind
#
# Print seconds spent resolving every provider id ($kind = id) or
# every DEV geom by name ($kind = name)
#
time_lookups()
{
	local n="$1" kind="$2"
	local start end

	mesh_write mesh.xml "$n"
	GEOM_MESH=$PWD/mesh.xml
	export GEOM_MESH
	f_geom_get_all || atf_fail "f_geom_get_all"
	start=$( date "+%s.%N" )
	case "$kind" in
	id) check_providers ;;
	name) check_names "$n" ;;
	*) atf_fail "kind $kind"
	esac
	end=$( date "+%s.%N" )
	awk -v a="$start" -v b="$end" 'BEGIN { printf "%.4f\n", b - a }'
}

run_size()
{
	local n="$1" kind="$2"
	local seconds label

	prepare
	seconds=$( time_lookups "$n" "$kind" ) || atf_fail "time"
	case "$kind" in
	id) label=lookups ;;
	name) label=name_lookups ;;
	*) atf_fail "kind $kind"
	esac
	printf "n=%s %s=%s\n" "$n" "$label" "$seconds"
}

# mesh_write_special $file
#
# Names that are not shell identifiers, plus one shared name
#
mesh_write_special()
{
	local file="$1"

	printf "%s\n" \
		"<mesh>" \
		"<class id=\"0x10\">" \
		"<name>DEV</name>" \
		"<geom id=\"0x10001\">" \
		"<name>ada0.eli</name>" \
		"</geom>" \
		"<geom id=\"0x10002\">" \
		"<name>gpt/root</name>" \
		"</geom>" \
		"<geom id=\"0x10003\">" \
		"<name>gptid/aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee</name>" \
		"</geom>" \
		"</class>" \
		"<class id=\"0x20\">" \
		"<name>DISK</name>" \
		"<geom id=\"0x30001\">" \
		"<name>gpt/root</name>" \
		"</geom>" \
		"</class>" \
		"</mesh>" > "$file"
}

# expect_name $name $class $id
#
# The DEV or DISK geom of this name has this id
#
expect_name()
{
	local name="$1" class="$2" id="$3"
	local struct got

	struct=
	f_geom_find "$name" "$class" struct ||
		atf_fail "geom $name not found"
	got=
	$struct get id got || atf_fail "$struct has no id"
	[ "$got" = "$id" ] || atf_fail "geom $name id is [$got]"
}

atf_test_case lookups_100
lookups_100_head()
{
	atf_set "descr" "Time f_geom_find_by id for 100 disks"
}
lookups_100_body()
{
	run_size 100 id
}

atf_test_case lookups_200
lookups_200_head()
{
	atf_set "descr" "Time f_geom_find_by id for 200 disks"
}
lookups_200_body()
{
	run_size 200 id
}

atf_test_case name_lookups_100
name_lookups_100_head()
{
	atf_set "descr" "Time f_geom_find name for 100 disks"
}
name_lookups_100_body()
{
	run_size 100 name
}

atf_test_case name_lookups_200
name_lookups_200_head()
{
	atf_set "descr" "Time f_geom_find name for 200 disks"
}
name_lookups_200_body()
{
	run_size 200 name
}

atf_test_case name_chars
name_chars_head()
{
	atf_set "descr" "Resolve geom names that are not shell identifiers"
}
name_chars_body()
{
	local struct n

	prepare
	mesh_write_special mesh.xml
	GEOM_MESH=$PWD/mesh.xml
	export GEOM_MESH
	f_geom_get_all || atf_fail "f_geom_get_all"
	expect_name "ada0.eli" "$GEOM_CLASS_DEV" 0x10001
	expect_name "gpt/root" "$GEOM_CLASS_DEV" 0x10002
	expect_name "gpt/root" "$GEOM_CLASS_DISK" 0x30001
	expect_name "gptid/aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee" \
		"$GEOM_CLASS_DEV" 0x10003
	struct=
	f_geom_find "gpt/root" "$GEOM_CLASS_ANY" struct ||
		atf_fail "gpt/root any"
	[ "$struct" = "geom_class_1_geom_2 geom_class_2_geom_1" ] ||
		atf_fail "gpt/root any is [$struct]"
	struct=sentinel
	f_geom_find "no/such" $GEOM_CLASS_DEV struct &&
		atf_fail "no/such found"
	[ ! "$struct" ] || atf_fail "no/such is [$struct]"
	f_geom_find "" $GEOM_CLASS_DEV struct || atf_fail "list"
	n=0
	for struct in $struct; do
		n=$(( $n + 1 ))
	done
	[ "$n" -eq 3 ] || atf_fail "DEV list count $n"
}

atf_init_test_cases()
{
	atf_add_test_case lookups_100
	atf_add_test_case lookups_200
	atf_add_test_case name_lookups_100
	atf_add_test_case name_lookups_200
	atf_add_test_case name_chars
}

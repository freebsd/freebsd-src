# Copyright (c) 2026 Maxim Konovalov <maxim@FreeBSD.org>
#
# SPDX-License-Identifier: BSD-2-Clause
#

. $(atf_get_srcdir)/../common/utils.subr

# Table values are 32-bit, so a "skipto tablearg" or "call tablearg"
# target can be far past the last rule number.  Such a jump must end at
# the default rule, with and without the skipto cache.  Each entry is a
# target and the number of packets rules 200 and 65534 must count: 150
# lands on rule 200 and 65534 on rule 65534, the others skip both.
TARGETS="150:1:1 65534:0:1 65535:0:0 70000:0:0 2147483648:0:0 4294967295:0:0"

jump_setup()
{
	firewall_init "ipfw"

	epair=$(vnet_mkepair)
	vnet_mkjail alcatraz ${epair}b
	ifconfig ${epair}a 192.0.2.0/31 up
	jexec alcatraz ifconfig ${epair}b 192.0.2.1/31 up

	# Only the echo requests may reach the default rule.
	jexec alcatraz ipfw -q add 10 allow ip from any to any out
	jexec alcatraz ipfw -q add 20 allow ip6 from any to any
	jexec alcatraz ipfw -q table 1 create type addr valtype skipto
	jexec alcatraz ipfw -q add 100 $1 tablearg ip from 'table(1)' to any in
	jexec alcatraz ipfw -q add 200 count ip from 192.0.2.0 to any in
	jexec alcatraz ipfw -q add 65534 count ip from 192.0.2.0 to any in
}

# Prints the packet count of the default rule, which "ipfw zero" does
# not reset.
default_count()
{
	jexec alcatraz ipfw show 65535 | awk '/ allow / { print $2 }'
}

# For every target and skipto cache state, one echo request must hit
# rule 100, rules 200 and 65534 as listed in TARGETS, and the default
# rule, which lets it through.
jump_check()
{
	for entry in ${TARGETS}; do
		target=${entry%%:*}
		hits=${entry#*:}
		atf_check jexec alcatraz ipfw -q table 1 flush
		atf_check -o ignore \
		    jexec alcatraz ipfw table 1 add 192.0.2.0/32 ${target}
		for cache in disable enable; do
			atf_check jexec alcatraz ipfw -q ${cache} skipto_cache
			atf_check jexec alcatraz ipfw -q zero
			n=$(default_count)
			atf_check -o ignore ping -c 1 -t 2 192.0.2.1
			atf_check -o match:"^00100 +1 " \
			    jexec alcatraz ipfw show 100
			atf_check -o match:"^00200 +${hits%:*} " \
			    jexec alcatraz ipfw show 200
			atf_check -o match:"^65534 +${hits#*:} " \
			    jexec alcatraz ipfw show 65534
			atf_check -o match:"^65535 +$((n + 1)) +[0-9]+ allow " \
			    jexec alcatraz ipfw show 65535
		done
	done
}

atf_test_case "skipto_tablearg_range" "cleanup"
skipto_tablearg_range_head()
{
	atf_set descr 'skipto tablearg to a rule and past the last rule'
	atf_set require.user root
}

skipto_tablearg_range_body()
{
	jump_setup skipto
	jump_check
}

skipto_tablearg_range_cleanup()
{
	firewall_cleanup "ipfw"
}

atf_test_case "call_tablearg_range" "cleanup"
call_tablearg_range_head()
{
	atf_set descr 'call tablearg to a rule and past the last rule'
	atf_set require.user root
}

call_tablearg_range_body()
{
	jump_setup call
	jump_check
}

call_tablearg_range_cleanup()
{
	firewall_cleanup "ipfw"
}

atf_init_test_cases()
{
	atf_add_test_case "skipto_tablearg_range"
	atf_add_test_case "call_tablearg_range"
}

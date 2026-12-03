# Copyright (c) 2026 Maxim Konovalov <maxim@FreeBSD.org>
#
# SPDX-License-Identifier: BSD-2-Clause
#

. $(atf_get_srcdir)/../common/utils.subr

NC="nc -w 1 -dnN"

setup_network()
{
	epair=$(vnet_mkepair)
	vnet_mkjail alcatraz ${epair}b
	atf_check ifconfig ${epair}a 192.0.2.0/31 up
	atf_check jexec alcatraz ifconfig ${epair}b 192.0.2.1/31 up

	# The sockets inetd accepts keep its credentials, root:wheel,
	# although echo itself runs as nobody.
	atf_check jexec alcatraz inetd -p $(pwd)/inetd.pid \
	    $(atf_get_srcdir)/uid_inetd.conf
	atf_check -o "inline:GOOD 82\n" ${NC} 192.0.2.1 82
}

atf_test_case "uid" "cleanup"
uid_head()
{
	atf_set descr 'Match packets by the user of their socket'
	atf_set require.user root
}

uid_body()
{
	firewall_init "ipfw"
	setup_network

	firewall_config "alcatraz" ipfw ipfw \
		"ipfw -q add 100 deny tcp from any to any uid 0 out"
	atf_check -s ignore -o empty -e ignore ${NC} 192.0.2.1 82

	firewall_config "alcatraz" ipfw ipfw \
		"ipfw -q add 100 deny tcp from any to any uid root out"
	atf_check -s ignore -o empty -e ignore ${NC} 192.0.2.1 82

	firewall_config "alcatraz" ipfw ipfw \
		"ipfw -q add 100 deny tcp from any to any uid 4242"
	atf_check -o "inline:GOOD 82\n" ${NC} 192.0.2.1 82
}

uid_cleanup()
{
	firewall_cleanup "ipfw"
}

atf_test_case "gid" "cleanup"
gid_head()
{
	atf_set descr 'Match packets by the group of their socket'
	atf_set require.user root
}

gid_body()
{
	firewall_init "ipfw"
	setup_network

	firewall_config "alcatraz" ipfw ipfw \
		"ipfw -q add 100 deny tcp from any to any gid 0 out"
	atf_check -s ignore -o empty -e ignore ${NC} 192.0.2.1 82

	firewall_config "alcatraz" ipfw ipfw \
		"ipfw -q add 100 deny tcp from any to any gid wheel out"
	atf_check -s ignore -o empty -e ignore ${NC} 192.0.2.1 82

	firewall_config "alcatraz" ipfw ipfw \
		"ipfw -q add 100 deny tcp from any to any gid 4242"
	atf_check -o "inline:GOOD 82\n" ${NC} 192.0.2.1 82
}

gid_cleanup()
{
	firewall_cleanup "ipfw"
}

atf_init_test_cases()
{
	atf_add_test_case "gid"
	atf_add_test_case "uid"
}

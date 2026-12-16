# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2022 Gleb Smirnoff <glebius@FreeBSD.org>
# Copyright (c) 2022 Pavel Polyakov <bsd@kobyla.org>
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

. $(atf_get_srcdir)/../common/utils.subr

atf_test_case "local" "cleanup"
local_head()
{
	atf_set descr 'Test that fwd 127.0.0.1,port works'
	atf_set require.user root
}

local_body()
{
	firewall_init "ipfw"

	epair=$(vnet_mkepair)
	vnet_mkjail alcatraz ${epair}b

	atf_check ifconfig ${epair}a 192.0.2.0/31 up
	atf_check -o ignore route add 192.0.2.3/32 192.0.2.1

	atf_check jexec alcatraz ifconfig lo0 127.0.0.1/8 up
	atf_check jexec alcatraz ifconfig ${epair}b 192.0.2.1/31 up
	atf_check -o ignore jexec alcatraz route add default 192.0.2.0
	atf_check jexec alcatraz inetd -p $(pwd)/inetd.pid $(atf_get_srcdir)/fwd_inetd.conf

	firewall_config alcatraz ipfw ipfw \
	    "ipfw add 10 fwd 127.0.0.1,82 tcp from any to any dst-port 80 in via ${epair}b" \
	    "ipfw add 20 allow all from any to any"

	# Sanity check
	atf_check -o ignore ping -i .1 -c 3 -s 1200 192.0.2.1

	reply=$(nc -nN 192.0.2.3 80 < /dev/null)
	atf_check [ "${reply}" = "GOOD 82" ]
}

local_cleanup()
{
	firewall_cleanup $1
}

atf_test_case "local_out_v6" "cleanup"
local_out_v6_head()
{
	atf_set descr 'Test that an outbound IPv6 fwd to ::1 delivers our own packets'
	atf_set require.user root
}

local_out_v6_body()
{
	firewall_init "ipfw"

	epair=$(vnet_mkepair)
	vnet_mkjail alcatraz ${epair}b

	atf_check ifconfig -j alcatraz lo0 up
	atf_check ifconfig -j alcatraz ${epair}b inet6 2001:db8:42::2/64 up \
	    no_dad

	# ip6_input() gets the packet from ip6_output() on lo0, with our own
	# address as its source; it is not spoofed.
	firewall_config alcatraz ipfw ipfw \
	    "ipfw add 10 fwd ::1 ip6 from any to 2001:db8:42::2 out" \
	    "ipfw add 20 allow all from any to any"
	atf_check -o ignore jexec alcatraz ping -6 -c 1 -W 1 2001:db8:42::2
	atf_check -o match:'[[:space:]]0 packets that violated scope rules' \
	    netstat -j alcatraz -s -p ip6
}

local_out_v6_cleanup()
{
	firewall_cleanup $1
}

atf_test_case "nexthop_v6" "cleanup"
nexthop_v6_head()
{
	atf_set descr 'Test that an inbound IPv6 fwd rule chooses the next hop'
	atf_set require.user root
}

nexthop_v6_body()
{
	firewall_init "ipfw"

	epair_c=$(vnet_mkepair)
	epair_1=$(vnet_mkepair)
	epair_2=$(vnet_mkepair)

	vnet_mkjail rtr ${epair_c}b ${epair_1}a ${epair_2}a
	vnet_mkjail srv1 ${epair_1}b
	vnet_mkjail srv2 ${epair_2}b

	atf_check ifconfig ${epair_c}a inet6 2001:db8:1::2/64 up no_dad \
	    -ifdisabled
	atf_check -o ignore route add -6 2001:db8:4::/64 2001:db8:1::1

	atf_check ifconfig -j rtr ${epair_c}b inet6 2001:db8:1::1/64 up no_dad
	atf_check ifconfig -j rtr ${epair_1}a inet6 2001:db8:2::1/64 up no_dad
	atf_check ifconfig -j rtr ${epair_2}a inet6 2001:db8:3::1/64 up no_dad
	atf_check -o ignore sysctl -j rtr net.inet6.ip6.forwarding=1
	atf_check -o ignore route -j rtr add -6 2001:db8:4::/64 2001:db8:2::2

	# 2001:db8:4::1 lives on srv2, but the route points to srv1.
	atf_check ifconfig -j srv1 ${epair_1}b inet6 2001:db8:2::2/64 up no_dad
	atf_check ifconfig -j srv2 ${epair_2}b inet6 2001:db8:3::2/64 up no_dad
	atf_check ifconfig -j srv2 ${epair_2}b inet6 fe80::2%${epair_2}b/64 \
	    alias
	atf_check ifconfig -j srv2 lo0 inet6 2001:db8:4::1/128 up
	atf_check -o ignore route -j srv2 add -6 default 2001:db8:3::1

	firewall_config rtr ipfw ipfw \
	    "ipfw add 20 allow all from any to any"
	atf_check -s exit:2 -o ignore ping -6 -c 1 -W 1 2001:db8:4::1

	for path in fast slow; do
		vnet_ip6_forward_path rtr ${path} ||
		    atf_skip "This test requires ipsec"
		for nexthop in 2001:db8:3::2 fe80::2%${epair_2}a; do
			firewall_config rtr ipfw ipfw \
			    "ipfw add 10 fwd ${nexthop} ip6 from any to 2001:db8:4::1 in via ${epair_c}b" \
			    "ipfw add 20 allow all from any to any"
			atf_check -o ignore ping -6 -c 1 -W 1 2001:db8:4::1
		done
	done
}

nexthop_v6_cleanup()
{
	firewall_cleanup $1
}

atf_test_case "nexthop_v4" "cleanup"
nexthop_v4_head()
{
	atf_set descr 'Test that an inbound IPv4 fwd rule chooses the next hop'
	atf_set require.user root
}

nexthop_v4_body()
{
	firewall_init "ipfw"

	epair_c=$(vnet_mkepair)
	epair_1=$(vnet_mkepair)
	epair_2=$(vnet_mkepair)

	vnet_mkjail rtr ${epair_c}b ${epair_1}a ${epair_2}a
	vnet_mkjail srv1 ${epair_1}b
	vnet_mkjail srv2 ${epair_2}b

	atf_check ifconfig ${epair_c}a 192.0.2.2/30 up
	atf_check -o ignore route add 198.51.100.0/24 192.0.2.1

	atf_check ifconfig -j rtr ${epair_c}b 192.0.2.1/30 up
	atf_check ifconfig -j rtr ${epair_1}a 192.0.2.5/30 up
	atf_check ifconfig -j rtr ${epair_2}a 192.0.2.9/30 up
	atf_check -o ignore sysctl -j rtr net.inet.ip.forwarding=1
	atf_check -o ignore route -j rtr add 198.51.100.0/24 192.0.2.6

	# 198.51.100.1 lives on srv2, but the route points to srv1.
	atf_check ifconfig -j srv1 ${epair_1}b 192.0.2.6/30 up
	atf_check ifconfig -j srv2 ${epair_2}b 192.0.2.10/30 up
	atf_check ifconfig -j srv2 lo0 198.51.100.1/32 up
	atf_check -o ignore route -j srv2 add default 192.0.2.9

	firewall_config rtr ipfw ipfw \
	    "ipfw add 20 allow all from any to any"
	atf_check -s exit:2 -o ignore ping -c 1 -t 1 198.51.100.1

	# The next hop is on a connected network, so the router has to
	# resolve its address and not the packet's destination.
	firewall_config rtr ipfw ipfw \
	    "ipfw add 10 fwd 192.0.2.10 ip4 from any to 198.51.100.1 in via ${epair_c}b" \
	    "ipfw add 20 allow all from any to any"
	atf_check -o ignore ping -c 1 -t 1 198.51.100.1
}

nexthop_v4_cleanup()
{
	firewall_cleanup $1
}

atf_test_case "nexthop_nat_v4" "cleanup"
nexthop_nat_v4_head()
{
	atf_set descr 'Test that an inbound IPv4 fwd rule chooses the next hop after nat'
	atf_set require.user root
}

nexthop_nat_v4_body()
{
	firewall_init "ipfw"
	nat_init "ipfw"

	epair_c=$(vnet_mkepair)
	epair_1=$(vnet_mkepair)
	epair_2=$(vnet_mkepair)

	vnet_mkjail rtr ${epair_c}b ${epair_1}a ${epair_2}a
	vnet_mkjail srv1 ${epair_1}b
	vnet_mkjail srv2 ${epair_2}b

	atf_check ifconfig ${epair_c}a 192.0.2.2/30 up
	atf_check -o ignore route add 198.51.100.0/24 192.0.2.1

	atf_check ifconfig -j rtr ${epair_c}b 192.0.2.1/30 up
	atf_check ifconfig -j rtr ${epair_1}a 192.0.2.5/30 up
	atf_check ifconfig -j rtr ${epair_2}a 192.0.2.9/30 up
	atf_check -o ignore sysctl -j rtr net.inet.ip.forwarding=1
	atf_check -o ignore sysctl -j rtr net.inet.ip.fw.one_pass=0
	atf_check -o ignore route -j rtr add 198.51.100.0/24 192.0.2.6

	# 198.51.100.1 lives on srv2, but the route points to srv1.
	atf_check ifconfig -j srv1 ${epair_1}b 192.0.2.6/30 up
	atf_check ifconfig -j srv2 ${epair_2}b 192.0.2.10/30 up
	atf_check ifconfig -j srv2 lo0 198.51.100.1/32 up
	atf_check -o ignore route -j srv2 add default 192.0.2.9

	# nat rewrites 198.51.100.9 to 198.51.100.1 on the way in.
	firewall_config rtr ipfw ipfw \
	    "ipfw nat 1 config redirect_addr 198.51.100.1 198.51.100.9" \
	    "ipfw add 10 nat 1 ip4 from any to any via ${epair_c}b" \
	    "ipfw add 30 allow all from any to any"
	atf_check -s exit:2 -o ignore ping -c 1 -t 1 198.51.100.9

	# After nat, the packet goes on to the fwd rule, which must win over
	# the route to its new destination.
	firewall_config rtr ipfw ipfw \
	    "ipfw nat 1 config redirect_addr 198.51.100.1 198.51.100.9" \
	    "ipfw add 10 nat 1 ip4 from any to any via ${epair_c}b" \
	    "ipfw add 20 fwd 192.0.2.10 ip4 from any to 198.51.100.1 in via ${epair_c}b" \
	    "ipfw add 30 allow all from any to any"
	atf_check -o ignore ping -c 1 -t 1 198.51.100.9
}

nexthop_nat_v4_cleanup()
{
	firewall_cleanup $1
}

atf_test_case "nexthop_mtu_v6" "cleanup"
nexthop_mtu_v6_head()
{
	atf_set descr 'Test that an outbound IPv6 fwd rule uses the MTU of its next hop'
	atf_set require.user root
}

nexthop_mtu_v6_body()
{
	firewall_init "ipfw"

	epair_c=$(vnet_mkepair)
	epair_1=$(vnet_mkepair)
	epair_2=$(vnet_mkepair)

	vnet_mkjail rtr ${epair_c}b ${epair_1}a ${epair_2}a
	vnet_mkjail srv1 ${epair_1}b
	vnet_mkjail srv2 ${epair_2}b

	atf_check ifconfig ${epair_c}a inet6 2001:db8:1::2/64 up no_dad \
	    -ifdisabled
	atf_check -o ignore route add -6 2001:db8:4::/64 2001:db8:1::1
	atf_check -o ignore route add -6 2001:db8:5::/64 2001:db8:1::1

	# The link to srv1 has an MTU of 1500, the link to srv2 1280.
	atf_check ifconfig -j rtr ${epair_c}b inet6 2001:db8:1::1/64 up no_dad
	atf_check ifconfig -j rtr ${epair_1}a inet6 2001:db8:2::1/64 up no_dad
	atf_check ifconfig -j rtr ${epair_2}a mtu 1280
	atf_check ifconfig -j rtr ${epair_2}a inet6 2001:db8:3::1/64 up no_dad
	atf_check -o ignore sysctl -j rtr net.inet6.ip6.forwarding=1
	atf_check -o ignore route -j rtr add -6 2001:db8:4::/64 2001:db8:2::2
	atf_check -o ignore route -j rtr add -6 2001:db8:5::/64 2001:db8:3::2

	# 2001:db8:4::1 lives on srv2 and 2001:db8:5::1 on srv1, each behind
	# the route to the other.
	atf_check ifconfig -j srv1 ${epair_1}b inet6 2001:db8:2::2/64 up no_dad
	atf_check ifconfig -j srv1 lo0 inet6 2001:db8:5::1/128 up
	atf_check -o ignore route -j srv1 add -6 default 2001:db8:2::1
	atf_check ifconfig -j srv2 ${epair_2}b inet6 2001:db8:3::2/64 up no_dad
	atf_check ifconfig -j srv2 lo0 inet6 2001:db8:4::1/128 up
	atf_check -o ignore route -j srv2 add -6 default 2001:db8:3::1

	firewall_config rtr ipfw ipfw \
	    "ipfw add 10 fwd 2001:db8:3::2 ip6 from any to 2001:db8:4::1 out via ${epair_1}a" \
	    "ipfw add 20 fwd 2001:db8:2::2 ip6 from any to 2001:db8:5::1 out via ${epair_2}a" \
	    "ipfw add 30 allow all from any to any"

	n=0
	for path in fast slow; do
		vnet_ip6_forward_path rtr ${path} ||
		    atf_skip "This test requires ipsec"
		# Forget the path MTU the last round learned.
		atf_check -o ignore sysctl net.inet.tcp.hostcache.purgenow=1

		# 1348 bytes do not fit the next hop's link.  ping -u sends them
		# whole instead of in fragments of the minimum IPv6 MTU.
		n=$((n + 1))
		atf_check -s exit:2 -o ignore -e ignore \
		    ping -6 -u -c 1 -W 1 -s 1300 2001:db8:4::1
		atf_check -o match:"[[:space:]]${n} packet too big" \
		    netstat -j rtr -s -p icmp6

		# They fit the next hop's link, though not the route's.
		atf_check -o ignore ping -6 -u -c 1 -W 1 -s 1300 2001:db8:5::1
		atf_check -o match:"[[:space:]]${n} packet too big" \
		    netstat -j rtr -s -p icmp6
	done
}

nexthop_mtu_v6_cleanup()
{
	firewall_cleanup $1
}

atf_init_test_cases()
{
	atf_add_test_case "local"
	atf_add_test_case "local_out_v6"
	atf_add_test_case "nexthop_v6"
	atf_add_test_case "nexthop_v4"
	atf_add_test_case "nexthop_nat_v4"
	atf_add_test_case "nexthop_mtu_v6"
}

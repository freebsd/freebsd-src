#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2023 Igor Ostapenko <pm@igoro.pro>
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
# pf divert-to action test cases
#
#  -----------|           |--     |----|     ----|            |-----------
# ( ) inbound |pf_check_in|  ) -> |host| -> ( )  |pf_check_out| outbound  )
#  -----------|     |     |--     |----|     ----|     |      |-----------
#                   |                                  |
#                  \|/                                \|/
#                |------|                           |------|
#                |divapp|                           |divapp|
#                |------|                           |------|
#
# The basic cases:
#   - inbound > diverted               | divapp terminated
#   - inbound > diverted > inbound     | host terminated
#   - inbound > diverted > outbound    | network terminated
#   - outbound > diverted              | divapp terminated
#   - outbound > diverted > outbound   | network terminated
#   - outbound > diverted > inbound    | e.g. host terminated
#
# When a packet is diverted, forwarded, and possibly diverted again:
#   - inbound > diverted > inbound > forwarded
#         > outbound                       | network terminated
#   - inbound > diverted > inbound > forwarded
#         > outbound > diverted > outbound | network terminated
#
# Test case naming legend:
# in - inbound
# div - diverted
# out - outbound
# fwd - forwarded
# dn - delayed by dummynet
#

. $(atf_get_srcdir)/utils.subr

atf_test_case "in_div" "cleanup"
in_div_head()
{
	atf_set descr 'Test inbound > diverted | divapp terminated'
	atf_set require.user root
	atf_set require.kmods ipdivert
}
in_div_body()
{
	pft_init

	epair=$(vnet_mkepair)
	vnet_mkjail div ${epair}b
	atf_check ifconfig ${epair}a 192.0.2.1/24 up
	atf_check ifconfig ${epair}a inet6 2001:db8::1/64 no_dad
	atf_check jexec div ifconfig ${epair}b 192.0.2.2/24 up
	atf_check jexec div ifconfig ${epair}b inet6 2001:db8::2/64 no_dad

	# Sanity check
	atf_check -o ignore ping -c3 192.0.2.2
	atf_check -o ignore ping -c3 2001:db8::2

	jexec div pfctl -e
	pft_set_rules div \
	    "pass all" \
	    "pass in inet proto icmp icmp-type echoreq divert-to 127.0.0.1 port 2000" \
	    "pass in inet6 proto icmp6 icmp6-type echoreq divert-to ::1 port 2000"

	jexec div $(atf_get_srcdir)/../common/divapp 2000 expect-single-pkt &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# divapp is expected to "eat" the packet
	atf_check -s not-exit:0 -o ignore ping -c1 -t1 192.0.2.2

	wait $divapp_pid

	jexec div $(atf_get_srcdir)/../common/divapp 2000 expect-single-pkt &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# divapp is expected to "eat" the packet
	atf_check -s not-exit:0 -o ignore ping -c1 -t1 2001:db8::2

	wait $divapp_pid
}
in_div_cleanup()
{
	pft_cleanup
}

atf_test_case "in_div_in" "cleanup"
in_div_in_head()
{
	atf_set descr 'Test inbound > diverted > inbound | host terminated'
	atf_set require.user root
	atf_set require.kmods ipdivert
}
in_div_in_body()
{
	pft_init

	epair=$(vnet_mkepair)
	vnet_mkjail div ${epair}b
	atf_check ifconfig ${epair}a 192.0.2.1/24 up
	atf_check ifconfig ${epair}a inet6 2001:db8::1/64 no_dad
	atf_check jexec div ifconfig ${epair}b 192.0.2.2/24 up
	atf_check jexec div ifconfig ${epair}b inet6 2001:db8::2/64 no_dad

	# Sanity check
	atf_check -o ignore ping -c3 192.0.2.2
	atf_check -o ignore ping -c3 2001:db8::2

	jexec div pfctl -e
	pft_set_rules div \
	    "pass all" \
	    "pass in inet proto icmp icmp-type echoreq divert-to 127.0.0.1 port 2000 no state" \
	    "pass in inet6 proto icmp6 icmp6-type echoreq divert-to ::1 port 2000 no state"

	jexec div $(atf_get_srcdir)/../common/divapp 2000 expect-single-pkt divert-back &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# divapp is NOT expected to "eat" the packet
	atf_check -s exit:0 -o ignore ping -c1 192.0.2.2

	wait $divapp_pid

	jexec div $(atf_get_srcdir)/../common/divapp 2000 expect-single-pkt divert-back &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# divapp is expected to "eat" the packet
	atf_check -s exit:0 -o ignore ping -c1 -t1 2001:db8::2

	wait $divapp_pid
}
in_div_in_cleanup()
{
	pft_cleanup
}

atf_test_case "in_rdr_div_in" "cleanup"
in_rdr_div_in_head()
{
	atf_set descr 'Test inbound > redirected and diverted > inbound | host terminated'
	atf_set require.user root
	atf_set require.kmods ipdivert
}
in_rdr_div_in_body()
{
	pft_init

	epair=$(vnet_mkepair)
	vnet_mkjail div ${epair}b
	atf_check ifconfig ${epair}a 192.0.2.1/24 up
	atf_check jexec div ifconfig ${epair}b 192.0.2.2/24 up
	atf_check jexec div ifconfig ${epair}b inet alias 192.0.2.3/32

	jexec div nc -k -l 192.0.2.2 8080 < /dev/null &
	sleep 1

	# Sanity check
	atf_check -s exit:0 -e ignore nc -z -w 3 192.0.2.2 8080

	jexec div pfctl -e
	pft_set_rules div \
	    "rdr on ${epair}b inet proto tcp from any to 192.0.2.3 port 80 -> 192.0.2.2 port 8080" \
	    "pass all" \
	    "pass in on ${epair}b inet proto tcp to 192.0.2.2 port 8080 divert-to 127.0.0.1 port 2000"

	jexec div $(atf_get_srcdir)/../common/divapp 2000 divert-back &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# pf sees the SYN again after the divapp, already redirected, and
	# creates a second state next to the one that did the redirection.
	atf_check -s exit:0 -e ignore nc -z -w 3 192.0.2.3 80

	wait $divapp_pid
}
in_rdr_div_in_cleanup()
{
	pft_cleanup
}

atf_test_case "out_div" "cleanup"
out_div_head()
{
	atf_set descr 'Test outbound > diverted | divapp terminated'
	atf_set require.user root
	atf_set require.kmods ipdivert
}
out_div_body()
{
	pft_init

	epair=$(vnet_mkepair)
	vnet_mkjail div ${epair}b
	atf_check ifconfig ${epair}a 192.0.2.1/24 up
	atf_check ifconfig ${epair}a inet6 2001:db8::1/64 no_dad
	atf_check jexec div ifconfig ${epair}b 192.0.2.2/24 up
	atf_check jexec div ifconfig ${epair}b inet6 2001:db8::2/64 no_dad

	# Sanity check
	atf_check -o ignore ping -c3 192.0.2.2
	atf_check -o ignore ping -c3 2001:db8::2

	jexec div pfctl -e
	pft_set_rules div \
	    "pass all" \
	    "pass in inet proto icmp icmp-type echoreq no state" \
	    "pass out inet proto icmp icmp-type echorep divert-to 127.0.0.1 port 2000 no state" \
	    "pass in inet6 proto icmp6 icmp6-type echoreq no state" \
	    "pass out inet6 proto icmp6 icmp6-type echorep divert-to ::1 port 2000 no state"

	jexec div $(atf_get_srcdir)/../common/divapp 2000 expect-single-pkt &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# divapp is expected to "eat" the packet
	atf_check -s not-exit:0 -o ignore ping -c1 -t1 192.0.2.2

	wait $divapp_pid

	jexec div $(atf_get_srcdir)/../common/divapp 2000 expect-single-pkt &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# divapp is expected to "eat" the packet
	atf_check -s not-exit:0 -o ignore ping -c1 -t1 2001:db8::2

	wait $divapp_pid
}
out_div_cleanup()
{
	pft_cleanup
}

atf_test_case "out_div_out" "cleanup"
out_div_out_head()
{
	atf_set descr 'Test outbound > diverted > outbound | network terminated'
	atf_set require.user root
	atf_set require.kmods ipdivert
}
out_div_out_body()
{
	pft_init

	epair=$(vnet_mkepair)
	vnet_mkjail div ${epair}b
	atf_check ifconfig ${epair}a 192.0.2.1/24 up
	atf_check ifconfig ${epair}a inet6 2001:db8::1/64 no_dad
	atf_check jexec div ifconfig ${epair}b 192.0.2.2/24 up
	atf_check jexec div ifconfig ${epair}b inet6 2001:db8::2/64 no_dad

	# Sanity check
	atf_check -o ignore ping -c3 192.0.2.2
	atf_check -o ignore ping -c3 2001:db8::2

	jexec div pfctl -e
	pft_set_rules div \
	    "pass all" \
	    "pass in inet proto icmp icmp-type echoreq no state" \
	    "pass out inet proto icmp icmp-type echorep divert-to 127.0.0.1 port 2000 no state" \
	    "pass in inet6 proto icmp6 icmp6-type echoreq no state" \
	    "pass out inet6 proto icmp6 icmp6-type echorep divert-to ::1 port 2000 no state"

	jexec div $(atf_get_srcdir)/../common/divapp 2000 expect-single-pkt divert-back &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# divapp is NOT expected to "eat" the packet
	atf_check -s exit:0 -o ignore ping -c1 192.0.2.2

	wait $divapp_pid

	jexec div $(atf_get_srcdir)/../common/divapp 2000 expect-single-pkt divert-back &
	divapp_pid=$!
	# Wait for the divapp to be ready
	sleep 1

	# divapp is NOT expected to "eat" the packet
	atf_check -s exit:0 -o ignore ping -c1 2001:db8::2

	wait $divapp_pid
}
out_div_out_cleanup()
{
	pft_cleanup
}

atf_test_case "in_div_in_fwd_out_div_out" "cleanup"
in_div_in_fwd_out_div_out_head()
{
	atf_set descr 'Test inbound > diverted > inbound > forwarded > outbound > diverted > outbound | network terminated'
	atf_set require.user root
	atf_set require.kmods ipdivert
}
in_div_in_fwd_out_div_out_body()
{
	pft_init

	# host <a--epair0--b> router <a--epair1--b> site
	epair0=$(vnet_mkepair)
	epair1=$(vnet_mkepair)

	vnet_mkjail router ${epair0}b ${epair1}a
	atf_check ifconfig ${epair0}a 192.0.2.1/24 up
	atf_check ifconfig ${epair0}a inet6 2001:db8::1/64 no_dad
	atf_check -o ignore jexec router sysctl net.inet.ip.forwarding=1
	atf_check -o ignore jexec router sysctl net.inet6.ip6.forwarding=1
	atf_check jexec router ifconfig ${epair0}b 192.0.2.2/24 up
	atf_check jexec router ifconfig ${epair0}b inet6 2001:db8::2/64 no_dad
	atf_check jexec router ifconfig ${epair1}a 198.51.100.1/24 up
	atf_check jexec router ifconfig ${epair1}a inet6 2001:db9::1/64 no_dad

	vnet_mkjail site ${epair1}b
	jexec site ifconfig ${epair1}b 198.51.100.2/24 up
	jexec site ifconfig ${epair1}b inet6 2001:db9::2/64 no_dad
	jexec site route add default 198.51.100.1
	jexec site route -6 add default 2001:db9::1

	atf_check -o ignore route add -net 198.51.100.0/24 192.0.2.2
	atf_check -o ignore route -6 add -net 2001:db9::/64 2001:db8::2

	# Sanity check
	atf_check -o ignore ping -c3 192.0.2.2
	atf_check -o ignore ping -c3 2001:db8::2

	# Should be routed without pf
	atf_check -o ignore ping -c3 198.51.100.2
	atf_check -o ignore ping -c3 2001:db9::2

	jexec router pfctl -e
	pft_set_rules router \
	    "pass all" \
	    "pass in inet proto icmp icmp-type echoreq divert-to 127.0.0.1 port 2001 no state" \
	    "pass out inet proto icmp icmp-type echoreq divert-to 127.0.0.1 port 2002 no state" \
	    "pass in inet6 proto icmp6 icmp6-type echoreq divert-to ::1 port 2001 no state" \
	    "pass out inet6 proto icmp6 icmp6-type echoreq divert-to ::1 port 2002 no state"

	jexec router $(atf_get_srcdir)/../common/divapp 2001 expect-single-pkt divert-back &
	indivapp_pid=$!
	jexec router $(atf_get_srcdir)/../common/divapp 2002 expect-single-pkt divert-back &
	outdivapp_pid=$!
	# Wait for the divapps to be ready
	sleep 1

	# Both divapps are NOT expected to "eat" the packet
	atf_check -s exit:0 -o ignore ping -c1 198.51.100.2

	wait $indivapp_pid && wait $outdivapp_pid

	jexec router $(atf_get_srcdir)/../common/divapp 2001 expect-single-pkt divert-back &
	indivapp_pid=$!
	jexec router $(atf_get_srcdir)/../common/divapp 2002 expect-single-pkt divert-back &
	outdivapp_pid=$!
	# Wait for the divapps to be ready
	sleep 1

	# Both divapps are NOT expected to "eat" the packet
	atf_check -o ignore ping -c1 2001:db9::2

	wait $indivapp_pid && wait $outdivapp_pid
}
in_div_in_fwd_out_div_out_cleanup()
{
	pft_cleanup
}

atf_test_case "in_dn_in_div_in_out_div_out_dn_out" "cleanup"
in_dn_in_div_in_out_div_out_dn_out_head()
{
	atf_set descr 'Test inbound > delayed+diverted > outbound > diverted+delayed > outbound | network terminated'
	atf_set require.user root
	atf_set require.kmods dummynet ipdivert
}
in_dn_in_div_in_out_div_out_dn_out_body()
{
	pft_init

	epair=$(vnet_mkepair)
	vnet_mkjail alcatraz ${epair}b
	atf_check ifconfig ${epair}a 192.0.2.1/24 up
	atf_check ifconfig ${epair}a inet6 2001:db8::1/64 no_dad
	atf_check ifconfig ${epair}a ether 02:00:00:00:00:01
	atf_check jexec alcatraz ifconfig ${epair}b 192.0.2.2/24 up
	atf_check jexec alcatraz ifconfig ${epair}b inet6 2001:db8::2/64 no_dad

	# Sanity check
	atf_check -o ignore ping -c3 192.0.2.2
	atf_check -o ignore ping -c3 2001:db8::2

	# a) ping should time out due to very narrow dummynet pipes {

	jexec alcatraz dnctl pipe 1001 config bw 1Byte/s
	jexec alcatraz dnctl pipe 1002 config bw 1Byte/s

	jexec alcatraz pfctl -e
	pft_set_rules alcatraz \
	    "ether pass in from 02:00:00:00:00:01 l3 all dnpipe 1001" \
	    "ether pass out to 02:00:00:00:00:01 l3 all dnpipe 1002 " \
	    "pass all" \
	    "pass in inet proto icmp icmp-type echoreq divert-to 127.0.0.1 port 1001 no state" \
	    "pass out inet proto icmp icmp-type echorep divert-to 127.0.0.1 port 1002 no state" \
	    "pass in inet6 proto icmp6 icmp6-type echoreq divert-to ::1 port 1001 no state" \
	    "pass out inet6 proto icmp6 icmp6-type echorep divert-to ::1 port 1002 no state"

	jexec alcatraz $(atf_get_srcdir)/../common/divapp 1001 expect-single-pkt divert-back &
	indivapp_pid=$!
	jexec alcatraz $(atf_get_srcdir)/../common/divapp 1002 expect-single-pkt divert-back &
	outdivapp_pid=$!
	# Wait for the divapps to be ready
	sleep 1

	atf_check -s not-exit:0 -o ignore ping -c1 -s56 -t1 192.0.2.2

	wait $indivapp_pid
	atf_check_not_equal 0 $?
	wait $outdivapp_pid
	atf_check_not_equal 0 $?

	jexec alcatraz $(atf_get_srcdir)/../common/divapp 1001 expect-single-pkt divert-back &
	indivapp_pid=$!
	jexec alcatraz $(atf_get_srcdir)/../common/divapp 1002 expect-single-pkt divert-back &
	outdivapp_pid=$!
	# Wait for the divapps to be ready
	sleep 1

	atf_check -s not-exit:0 -o ignore ping -c1 -s56 -t1 2001:db8::2

	wait $indivapp_pid
	atf_check_not_equal 0 $?
	wait $outdivapp_pid
	atf_check_not_equal 0 $?

	# }

	# b) ping should NOT time out due to wide enough dummynet pipes {

	jexec alcatraz dnctl pipe 2001 config bw 100KByte/s
	jexec alcatraz dnctl pipe 2002 config bw 100KByte/s

	jexec alcatraz pfctl -e
	pft_set_rules alcatraz \
	    "ether pass in from 02:00:00:00:00:01 l3 all dnpipe 2001" \
	    "ether pass out to 02:00:00:00:00:01 l3 all dnpipe 2002 " \
	    "pass all" \
	    "pass in inet proto icmp icmp-type echoreq divert-to 127.0.0.1 port 2001 no state" \
	    "pass out inet proto icmp icmp-type echorep divert-to 127.0.0.1 port 2002 no state" \
	    "pass in inet6 proto icmp6 icmp6-type echoreq divert-to ::1 port 2001 no state" \
	    "pass out inet6 proto icmp6 icmp6-type echorep divert-to ::1 port 2002 no state"

	jexec alcatraz $(atf_get_srcdir)/../common/divapp 2001 expect-single-pkt divert-back &
	indivapp_pid=$!
	jexec alcatraz $(atf_get_srcdir)/../common/divapp 2002 expect-single-pkt divert-back &
	outdivapp_pid=$!
	# Wait for the divapps to be ready
	sleep 1

	atf_check -o ignore ping -c1 -s56 -t1 192.0.2.2

	wait $indivapp_pid
	atf_check_equal 0 $?
	wait $outdivapp_pid
	atf_check_equal 0 $?

	jexec alcatraz $(atf_get_srcdir)/../common/divapp 2001 expect-single-pkt divert-back &
	indivapp_pid=$!
	jexec alcatraz $(atf_get_srcdir)/../common/divapp 2002 expect-single-pkt divert-back &
	outdivapp_pid=$!
	# Wait for the divapps to be ready
	sleep 1

	atf_check -o ignore ping -c1 -s56 -t1 2001:db8::2

	wait $indivapp_pid
	atf_check_equal 0 $?
	wait $outdivapp_pid
	atf_check_equal 0 $?

	# }
}
in_dn_in_div_in_out_div_out_dn_out_cleanup()
{
	pft_cleanup
}

atf_test_case "pr260867" "cleanup"
pr260867_head()
{
	atf_set descr 'Test for the loop reported in PR260867'
	atf_set require.user root
	atf_set require.kmods ipdivert
}
pr260867_body()
{
	pft_init

	epair=$(vnet_mkepair)

	atf_check ifconfig ${epair}a 192.0.2.1/24 up
	atf_check ifconfig ${epair}a inet6 2001:db8::1/64 no_dad

	vnet_mkjail alcatraz ${epair}b
	atf_check jexec alcatraz ifconfig ${epair}b 192.0.2.2/24 up
	atf_check jexec alcatraz ifconfig ${epair}b inet6 2001:db8::2/64 no_dad

	# Sanity check
	atf_check -o ignore ping -c3 192.0.2.2
	atf_check -o ignore ping -c3 2001:db8::2

	jexec alcatraz /usr/sbin/inetd -p ${PWD}/inetd-echo.pid $(atf_get_srcdir)/echo_inetd.conf
	jexec alcatraz $(atf_get_srcdir)/../common/divapp 1001 expect-single-pkt divert-back &

	jexec alcatraz pfctl -e
	pft_set_rules alcatraz \
	    "pass in on ${epair}b proto tcp from any to port 7 divert-to 0.0.0.0 port 1001"

	reply=$(echo "foo" | nc -N 192.0.2.2 7)
	if [ "${reply}" != "foo" ]; then
		atf_fail "Did not receive v4 echo reply"
	fi

	reply=$(echo "foo" | nc -N -6 2001:db8::2 7)
	if [ "${reply}" != "foo" ]; then
		atf_fail "Did not receive v6 echo reply"
	fi
}
pr260867_cleanup()
{
	pft_cleanup
}

atf_test_case "pr260867_icmp" "cleanup"
pr260867_icmp_head()
{
	atf_set descr 'Variant of the PR260867 test'
	atf_set require.user root
	atf_set require.kmods ipdivert
}
pr260867_icmp_body()
{
	pft_init

	epair=$(vnet_mkepair)

	atf_check ifconfig ${epair}a 192.0.2.1/24 up
	atf_check ifconfig ${epair}a inet6 2001:db8::1/64 no_dad

	vnet_mkjail alcatraz ${epair}b
	atf_check jexec alcatraz ifconfig ${epair}b 192.0.2.2/24 up
	atf_check jexec alcatraz ifconfig ${epair}b inet6 2001:db8::2/64 no_dad

	# Sanity check
	atf_check -o ignore ping -c3 192.0.2.2
	atf_check -o ignore ping -c3 2001:db8::2

	jexec alcatraz $(atf_get_srcdir)/../common/divapp 1001 divert-back &

	jexec alcatraz pfctl -e
	pft_set_rules alcatraz \
	    "pass in on ${epair}b proto icmp from any to any divert-to 0.0.0.0 port 1001" \
	    "pass in on ${epair}b proto icmp6 from any to any divert-to :: port 1001"

	atf_check -o ignore ping -c 3 192.0.2.2
	atf_check -o ignore ping -c 3 2001:db8::2
}
pr260867_icmp_cleanup()
{
	pft_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case "in_div"
	atf_add_test_case "in_div_in"
	atf_add_test_case "in_rdr_div_in"

	atf_add_test_case "out_div"
	atf_add_test_case "out_div_out"

	atf_add_test_case "in_div_in_fwd_out_div_out"

	atf_add_test_case "in_dn_in_div_in_out_div_out_dn_out"

	atf_add_test_case "pr260867"
	atf_add_test_case "pr260867_icmp"
}

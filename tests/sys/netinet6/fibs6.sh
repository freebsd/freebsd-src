#!/usr/bin/env atf-sh
#-
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2020 Alexander V. Chernikov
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
#

. $(atf_get_srcdir)/../common/vnet.subr

atf_test_case "fibs6_ifroutes1_success" "cleanup"
fibs6_ifroutes1_success_head()
{

	atf_set descr 'Test IPv6 routes gets populated in the correct fib'
	atf_set require.user root
}

fibs6_ifroutes1_success_body()
{

	vnet_init

	net_dst="2001:db8::"
	jname="v6t-fibs6_ifroutes1_success"

	epair=$(vnet_mkepair)
	vnet_mkjail ${jname}a ${epair}a

	jexec ${jname}a sysctl net.fibs=2
	
	jexec ${jname}a ifconfig ${epair}a fib 1
	jexec ${jname}a ifconfig ${epair}a inet6 ${net_dst}1/64
	jexec ${jname}a ifconfig ${epair}a up


	# wait for DAD to complete
	while [ `jexec ${jname}a ifconfig | grep inet6 | grep -c tentative` != "0" ]; do
		sleep 0.1
	done
	# wait for lo0 to come up
	while [ `jexec ${jname}a ifconfig -l | grep -c lo0` = "0" ]; do
		sleep 0.1
	done
	jexec ${jname}a setfib 1 netstat -rn
	jexec ${jname}a ifconfig

	lladdr=`jexec ${jname}a ifconfig ${epair}a inet6 | awk '$1~/inet6/ && $2~/^fe80/{print$2}'`

	jexec ${jname}a setfib 1 route -6n get ${net_dst}/64
	jexec ${jname}a setfib 1 route -6n get ${net_dst}1/128
	jexec ${jname}a setfib 1 route -6n get fe80::%${epair}a/64
	jexec ${jname}a setfib 1 route -6n get ${lladdr}

	atf_check -s exit:0 -o ignore jexec ${jname}a setfib 1 route -6n get ${net_dst}/64
	atf_check -s exit:0 -o ignore jexec ${jname}a setfib 1 route -6n get ${net_dst}1/128
	atf_check -s exit:0 -o ignore jexec ${jname}a setfib 1 route -6n get fe80::%${epair}a/64
	atf_check -s exit:0 -o ignore jexec ${jname}a setfib 1 route -6n get ${lladdr}
}

fibs6_ifroutes1_success_cleanup()
{
	vnet_cleanup
}

atf_test_case "loopback_other_fib" "cleanup"
loopback_other_fib_head()
{
	atf_set descr 'Test that FIB 1 reaches an lo0 address on a router'
	atf_set require.user root
}

loopback_other_fib_body()
{
	vnet_init
	jname=fibs6_loop
	addr=2001:db8::1

	vnet_mkjail ${jname}
	atf_check -o ignore sysctl -j ${jname} net.fibs=2
	atf_check -o ignore sysctl -j ${jname} net.inet6.ip6.forwarding=1
	vnet_ip6_forward_path ${jname} fast || atf_fail "Cannot select fast path"
	atf_check ifconfig -j ${jname} lo0 inet6 ${addr}/128 up

	# lo0 is in FIB 0.  FIB 1 routes the address to lo0, as rc.d/routing
	# does for ::1 in every FIB.  A hop limit of 1 fails if the packet is
	# forwarded instead of delivered.
	atf_check -o ignore jexec ${jname} setfib 1 route add -6 -host ${addr} \
	    -iface lo0
	atf_check -o ignore jexec ${jname} setfib 1 ping -6 -c 1 -m 1 \
	    -S ${addr} ${addr}
}

loopback_other_fib_cleanup()
{
	vnet_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case "fibs6_ifroutes1_success"
	atf_add_test_case "loopback_other_fib"
}


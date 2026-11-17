# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2026 Gleb Smirnoff <glebius@FreeBSD.org>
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

atf_test_case "bpf" "cleanup"
bpf_head()
{
	atf_set descr 'Creates several rules with log and probes bpf taps'
	atf_set require.user root
}

bpf_body()
{
	firewall_init "ipfw"

	epair=$(vnet_mkepair)
	vnet_mkjail alcatraz ${epair}b
	ifconfig ${epair}a 192.0.2.0/31 up
	jexec alcatraz ifconfig ${epair}b 192.0.2.1/31 up

	# Create a bunch of statically and auto numbered logging rules
	rules="100 200 201"
	for r in ${rules}; do
		jexec alcatraz \
		    ipfw add ${r} count log udp from any to any 10${r}
	done
	auto=$(jexec alcatraz ipfw add count log udp from any to any 10666 \
	    | awk '{print $1}' | sed -Ee 's/^0+//')

	pids=""
	for r in ${rules} ${auto}; do
		jexec alcatraz tcpdump --immediate-mode -i ipfw${r} \
		    -w ${PWD}/${r}.pcap -c 1 &
		pids="${pids} $!"
	done

	# wait for tcpdumps to fully attach and block in bpfread()
	for p in ${pids}; do
		while [ $(ps -o wchan ${p} | tr "\n" " " | cut -w -f 2) != \
		    "bpf" ]; do
			sleep 0.01;
		done
	done

	for p in ${rules} 666; do
		echo foo | nc -u 192.0.2.1 10${p}
	done

	for p in ${pids}; do
		wait ${p}
		atf_check_equal 0 $?
	done

	# statically numbered taps
	for p in ${rules}; do
		atf_check -o match:"192.0.2.0.[0-9]+ > 192.0.2.1.10${p}: UDP" \
		    -e match:"reading from file [a-zA-Z0-9/.]+${p}.pcap" \
		    tcpdump -qnr ${PWD}/${p}.pcap
	done

	# autonumbered tap with 10666 port
	atf_check -o match:"192.0.2.0.[0-9]+ > 192.0.2.1.10666: UDP" \
	    -e match:"reading from file [a-zA-Z0-9/.]+${auto}.pcap" \
	    tcpdump -qnr ${PWD}/${auto}.pcap
}

bpf_cleanup()
{
	firewall_cleanup $1
}

atf_test_case "rtsock_comment" "cleanup"
rtsock_comment_head()
{
	atf_set descr 'Logs rules with long comments to the route socket'
	atf_set require.user root
}

rtsock_comment_body()
{
	firewall_init "ipfw"

	epair=$(vnet_mkepair)
	vnet_mkjail alcatraz ${epair}b
	ifconfig ${epair}a 192.0.2.0/31 up
	jexec alcatraz ifconfig ${epair}b 192.0.2.1/31 up

	# The comment travels in a sockaddr limited to 128 bytes, which
	# leaves room for 63 characters.  Longer ones used to overflow
	# the kernel's sockaddr buffer.
	for len in 1 63 64 79; do
		comment=$(jot -s "" -b c ${len})
		expect=$(jot -s "" -b c $((len > 63 ? 63 : len)))
		# A filter must not match a different comment, nor a
		# shorter one, unless it was cut to 63 characters.
		if [ ${len} -lt 63 ]; then
			other="${comment}d"
		else
			other="d${comment}"
		fi

		atf_check jexec alcatraz ipfw -q -f flush
		atf_check jexec alcatraz ipfw -q add 100 count log \
		    logamount 100 logdst rtsock ip from 192.0.2.0 to any in \
		    // ${comment}

		# Messages are only generated while somebody listens.
		jexec alcatraz stdbuf -o L ipfw internal monitor \
		    > all.out &
		pids=$!
		jexec alcatraz stdbuf -o L ipfw internal monitor \
		    "${comment}" > match.out &
		pids="${pids} $!"
		jexec alcatraz stdbuf -o L ipfw internal monitor \
		    "${other}" > other.out &
		pids="${pids} $!"
		for i in $(jot 10); do
			ping -c 1 -t 1 192.0.2.1 > /dev/null
			[ -s all.out ] && [ -s match.out ] && break
			sleep 0.5
		done
		# Give the last monitor time to print what it should not.
		sleep 0.5
		kill ${pids}
		wait ${pids}

		atf_check -o match:" // ${expect}\$" head -n 1 all.out
		atf_check -o match:" // ${expect}\$" head -n 1 match.out
		atf_check -o empty cat other.out
	done
}

rtsock_comment_cleanup()
{
	firewall_cleanup "ipfw"
}

atf_init_test_cases()
{
	atf_add_test_case "bpf"
	atf_add_test_case "rtsock_comment"
}

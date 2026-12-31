#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2021 The FreeBSD Foundation
#
# This software was developed by Mark Johnston under sponsorship
# from the FreeBSD Foundation.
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

. $(atf_get_srcdir)/../common/vnet.subr

atf_test_case "wg_basic" "cleanup"
wg_basic_head()
{
	atf_set descr 'Create a wg(4) tunnel over an epair and pass traffic between jails'
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_basic_body()
{
	local epair pri1 pri2 pub1 pub2 wg1 wg2
        local endpoint1 endpoint2 tunnel1 tunnel2

	pri1=$(wg genkey)
	pri2=$(wg genkey)

	endpoint1=192.168.2.1
	endpoint2=192.168.2.2
	tunnel1=169.254.0.1
	tunnel2=169.254.0.2

	epair=$(vnet_mkepair)

	vnet_init

	vnet_mkjail wgtest1 ${epair}a
	vnet_mkjail wgtest2 ${epair}b

	jexec wgtest1 ifconfig ${epair}a ${endpoint1}/24 up
	jexec wgtest2 ifconfig ${epair}b ${endpoint2}/24 up

	wg1=$(jexec wgtest1 ifconfig wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 listen-port 12345 \
	    private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)
	wg2=$(jexec wgtest2 ifconfig wg create)
	echo "$pri2" | jexec wgtest2 wg set $wg2 listen-port 12345 \
	    private-key /dev/stdin
	pub2=$(jexec wgtest2 wg show $wg2 public-key)

	atf_check -s exit:0 -o ignore \
	    jexec wgtest1 wg set $wg1 peer "$pub2" \
	    endpoint ${endpoint2}:12345 allowed-ips ${tunnel2}/32
	atf_check -s exit:0 \
	    jexec wgtest1 ifconfig $wg1 inet ${tunnel1}/24 up

	atf_check -s exit:0 -o ignore \
	    jexec wgtest2 wg set $wg2 peer "$pub1" \
	    endpoint ${endpoint1}:12345 allowed-ips ${tunnel1}/32
	atf_check -s exit:0 \
	    jexec wgtest2 ifconfig $wg2 inet ${tunnel2}/24 up

	# Generous timeout since the handshake takes some time.
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 -t 5 $tunnel2
	atf_check -s exit:0 -o ignore jexec wgtest2 ping -c 1 $tunnel1
}

wg_basic_cleanup()
{
	vnet_cleanup
}

atf_test_case "wg_basic_crossaf" "cleanup"
wg_basic_crossaf_head()
{
	atf_set descr 'Create a wg(4) tunnel and pass IPv4 traffic over an IPv6 nexthop'
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_basic_crossaf_body()
{
	local epair pri1 pri2 pub1 pub2 wg1 wg2
	local endpoint1 endpoint2 tunnel1 tunnel2
	local testnet testlocal testremote

	pri1=$(wg genkey)
	pri2=$(wg genkey)

	endpoint1=192.168.2.1
	endpoint2=192.168.2.2
	tunnel1=2001:db8:1::1
	tunnel2=2001:db8:1::2

	testnet=192.168.3.0/24
	testlocal=192.168.3.1
	testremote=192.168.3.2

	epair=$(vnet_mkepair)

	vnet_init

	vnet_mkjail wgtest1 ${epair}a
	vnet_mkjail wgtest2 ${epair}b

	jexec wgtest1 ifconfig ${epair}a ${endpoint1}/24 up
	jexec wgtest2 ifconfig ${epair}b ${endpoint2}/24 up

	wg1=$(jexec wgtest1 ifconfig wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 listen-port 12345 \
	    private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)
	wg2=$(jexec wgtest2 ifconfig wg create)
	echo "$pri2" | jexec wgtest2 wg set $wg2 listen-port 12345 \
	    private-key /dev/stdin
	pub2=$(jexec wgtest2 wg show $wg2 public-key)

	atf_check -s exit:0 -o ignore \
	    jexec wgtest1 wg set $wg1 peer "$pub2" \
	    endpoint ${endpoint2}:12345 allowed-ips ${tunnel2}/128,${testnet}
	atf_check -s exit:0 \
	    jexec wgtest1 ifconfig $wg1 inet6 ${tunnel1}/64 up

	atf_check -s exit:0 -o ignore \
	    jexec wgtest2 wg set $wg2 peer "$pub1" \
	    endpoint ${endpoint1}:12345 allowed-ips ${tunnel1}/128,${testnet}
	atf_check -s exit:0 \
	    jexec wgtest2 ifconfig $wg2 inet6 ${tunnel2}/64 up

	atf_check -s exit:0 jexec wgtest1 ifconfig $wg1 inet ${testlocal}/32
	atf_check -s exit:0 jexec wgtest2 ifconfig $wg2 inet ${testremote}/32

	# Generous timeout since the handshake takes some time.
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 -t 5 "$tunnel2"

	# Setup our IPv6 endpoint and routing
	atf_check -s exit:0 -o ignore \
		jexec wgtest1 route add -inet ${testnet} -inet6 "$tunnel2"
	atf_check -s exit:0 -o ignore \
		jexec wgtest2 route add -inet ${testnet} -inet6 "$tunnel1"
	# Now ping an address on the other side
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 -t 3 ${testremote}
}

wg_basic_crossaf_cleanup()
{
	vnet_cleanup
}

atf_test_case "wg_basic_netmap" "cleanup"
wg_basic_netmap_head()
{
	atf_set descr 'Create a wg(4) tunnel over an epair and pass traffic between jails with netmap'
	atf_set require.user root
	atf_set require.kmods if_wg netmap
}

wg_basic_netmap_body()
{
	local epair pri1 pri2 pub1 pub2 wg1 wg2
        local endpoint1 endpoint2 tunnel1 tunnel2 tunnel3 tunnel4
	local pid status

	pri1=$(wg genkey)
	pri2=$(wg genkey)

	endpoint1=192.168.2.1
	endpoint2=192.168.2.2
	tunnel1=192.168.3.1
	tunnel2=192.168.3.2
	tunnel3=192.168.3.3
	tunnel4=192.168.3.4

	epair=$(vnet_mkepair)

	vnet_init

	vnet_mkjail wgtest1 ${epair}a
	vnet_mkjail wgtest2 ${epair}b

	jexec wgtest1 ifconfig ${epair}a ${endpoint1}/24 up
	jexec wgtest2 ifconfig ${epair}b ${endpoint2}/24 up

	wg1=$(jexec wgtest1 ifconfig wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 listen-port 12345 \
	    private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)
	wg2=$(jexec wgtest2 ifconfig wg create)
	echo "$pri2" | jexec wgtest2 wg set $wg2 listen-port 12345 \
	    private-key /dev/stdin
	pub2=$(jexec wgtest2 wg show $wg2 public-key)

	atf_check -s exit:0 -o ignore \
	    jexec wgtest1 wg set $wg1 peer "$pub2" \
	    endpoint ${endpoint2}:12345 allowed-ips ${tunnel2}/32,${tunnel4}/32
	atf_check -s exit:0 \
	    jexec wgtest1 ifconfig $wg1 inet ${tunnel1}/24 up

	atf_check -s exit:0 -o ignore \
	    jexec wgtest2 wg set $wg2 peer "$pub1" \
	    endpoint ${endpoint1}:12345 allowed-ips ${tunnel1}/32,${tunnel3}/32
	atf_check -s exit:0 \
	    jexec wgtest2 ifconfig $wg2 inet ${tunnel2}/24 up

	atf_check -s exit:0 -o ignore \
	    jexec wgtest1 sysctl net.inet.ip.forwarding=1
	atf_check -s exit:0 -o ignore \
	    jexec wgtest2 sysctl net.inet.ip.forwarding=1

	jexec wgtest1 $(atf_get_srcdir)/bridge -w 0 -i netmap:wg0 -i netmap:wg0^ &
	pid=$!

	# Generous timeout since the handshake takes some time.
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 -t 5 $tunnel2
	atf_check -s exit:0 -o ignore jexec wgtest2 ping -c 1 $tunnel1

	# Verify that we cannot ping non-existent tunnel addresses.  In general
	# the remote side should respond with an ICMP message.
	atf_check -s exit:2 -o ignore jexec wgtest1 ping -c 1 -t 2 $tunnel4
	atf_check -s exit:2 -o ignore jexec wgtest2 ping -c 1 -t 2 $tunnel3

	# Send a packet using IP version 7, which should be dropped.
	atf_check -s exit:0 \
	    jexec wgtest1 $(atf_get_srcdir)/bpf_write $wg1 inet \
	    7f00000000000000000000000000000000000000000000

	# Make sure that the bridge is still functional.
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 $tunnel2
	atf_check -s exit:0 -o ignore jexec wgtest2 ping -c 1 $tunnel1

	atf_check -s exit:0 kill -TERM $pid
	wait $pid
	status=$?

	# Make sure that SIGTERM was received and handled.
	atf_check_equal $status 143
}

wg_basic_netmap_cleanup()
{
	vnet_cleanup
}

# The kernel is expected to silently ignore any attempt to add a peer with a
# public key identical to the host's.
atf_test_case "wg_key_peerdev_shared" "cleanup"
wg_key_peerdev_shared_head()
{
	atf_set descr 'Create a wg(4) interface with a shared pubkey between device and a peer'
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_key_peerdev_shared_body()
{
	local epair pri1 pub1 wg1
        local endpoint1 tunnel1

	pri1=$(wg genkey)

	endpoint1=192.168.2.1
	tunnel1=169.254.0.1

	vnet_mkjail wgtest1

	wg1=$(jexec wgtest1 ifconfig wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 listen-port 12345 \
	    private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)

	atf_check -s exit:0 \
	    jexec wgtest1 wg set ${wg1} peer "${pub1}" \
	    allowed-ips "${tunnel1}/32"

	atf_check -o empty jexec wgtest1 wg show ${wg1} peers
}

wg_key_peerdev_shared_cleanup()
{
	vnet_cleanup
}

# When a wg(8) interface has a private key reassigned that corresponds to the
# public key already on a peer, the kernel is expected to deconfigure the peer
# to resolve the conflict.
atf_test_case "wg_key_peerdev_makeshared" "cleanup"
wg_key_peerdev_makeshared_head()
{
	atf_set descr 'Create a wg(4) interface and assign peer key to device'
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_key_peerdev_makeshared_body()
{
	local epair pri1 pub1 pri2 wg1 wg2
        local endpoint1 tunnel1

	pri1=$(wg genkey)
	pri2=$(wg genkey)

	endpoint1=192.168.2.1
	tunnel1=169.254.0.1

	vnet_mkjail wgtest1

	wg1=$(jexec wgtest1 ifconfig wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 listen-port 12345 \
	    private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)
	wg2=$(jexec wgtest1 ifconfig wg create)
	echo "$pri2" | jexec wgtest1 wg set $wg2 listen-port 12345 \
	    private-key /dev/stdin

	atf_check -s exit:0 -o ignore \
	    jexec wgtest1 wg set ${wg2} peer "${pub1}" \
	    allowed-ips "${tunnel1}/32"

	atf_check -o not-empty jexec wgtest1 wg show ${wg2} peers

	jexec wgtest1 sh -c "echo '${pri1}' > pri1"

	atf_check -s exit:0 \
	   jexec wgtest1 wg set ${wg2} private-key pri1

	atf_check -o empty jexec wgtest1 wg show ${wg2} peers
}

wg_key_peerdev_makeshared_cleanup()
{
	vnet_cleanup
}

# The kernel is expected to create the wg socket in the jail context that the
# wg interface was created in, even if the interface is moved to a different
# vnet.
atf_test_case "wg_vnet_parent_routing" "cleanup"
wg_vnet_parent_routing_head()
{
	atf_set descr 'Create a wg(4) tunnel without epairs and pass traffic between jails'
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_vnet_parent_routing_body()
{
	local pri1 pri2 pub1 pub2 wg1 wg2
        local tunnel1 tunnel2

	pri1=$(wg genkey)
	pri2=$(wg genkey)

	tunnel1=169.254.0.1
	tunnel2=169.254.0.2

	vnet_init

	wg1=$(ifconfig wg create)
	wg2=$(ifconfig wg create)

	atf_check ifconfig lo0 inet 127.0.0.1/8

	vnet_mkjail wgtest1 ${wg1}
	vnet_mkjail wgtest2 ${wg2}

	echo "$pri1" | jexec wgtest1 wg set $wg1 listen-port 12345 \
	    private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)
	echo "$pri2" | jexec wgtest2 wg set $wg2 listen-port 12346 \
	    private-key /dev/stdin
	pub2=$(jexec wgtest2 wg show $wg2 public-key)

	atf_check -s exit:0 -o ignore \
	    jexec wgtest1 wg set $wg1 peer "$pub2" \
	    endpoint 127.0.0.1:12346 allowed-ips ${tunnel2}/32
	atf_check -s exit:0 \
	    jexec wgtest1 ifconfig $wg1 inet ${tunnel1}/24 up

	atf_check -s exit:0 -o ignore \
	    jexec wgtest2 wg set $wg2 peer "$pub1" \
	    endpoint 127.0.0.1:12345 allowed-ips ${tunnel1}/32
	atf_check -s exit:0 \
	    jexec wgtest2 ifconfig $wg2 inet ${tunnel2}/24 up

	# Sanity check ICMP counters; should clearly be nothing on these new
	# jails.  We'll check them as we go to ensure that the ICMP packets
	# generated really are being handled by the jails' vnets.
	atf_check -o not-match:"histogram" jexec wgtest1 netstat -s -p icmp
	atf_check -o not-match:"histogram" jexec wgtest2 netstat -s -p icmp

	# Generous timeout since the handshake takes some time.
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 -t 5 $tunnel2
	atf_check -o match:"echo reply: 1" jexec wgtest1 netstat -s -p icmp
	atf_check -o match:"echo: 1" jexec wgtest2 netstat -s -p icmp

	atf_check -s exit:0 -o ignore jexec wgtest2 ping -c 1 $tunnel1
	atf_check -o match:"echo reply: 1" jexec wgtest2 netstat -s -p icmp
	atf_check -o match:"echo: 1" jexec wgtest1 netstat -s -p icmp
}

wg_vnet_parent_routing_cleanup()
{
	vnet_cleanup
}

# The kernel should now allow removing a single allowed-ip without having to
# replace the whole list.  We can't really test the atomicity of it all that
# easily, but we'll trust that it worked right if just that addr/mask is gone.
atf_test_case "wg_allowedip_incremental" "cleanup"
wg_allowedip_incremental_head()
{
	atf_set descr "Add/remove allowed-ips from a peer with the +/- incremental syntax"
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_allowedip_incremental_body()
{
	local pri1 pri2 pub1 pub2 wg1
	local tunnel1 tunnel2 tunnel3

	pri1=$(wg genkey)
	pri2=$(wg genkey)
	pub2=$(echo "$pri2" | wg pubkey)

	tunnel1=169.254.0.1
	tunnel2=169.254.0.2
	tunnel3=169.254.0.3

	vnet_mkjail wgtest1

	wg1=$(jexec wgtest1 ifconfig wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "${tunnel1}/32,${tunnel2}/32"

	atf_check -o save:wg.allowed jexec wgtest1 wg show $wg1 allowed-ips
	atf_check grep -q "${tunnel1}/32" wg.allowed
	atf_check grep -q "${tunnel2}/32" wg.allowed

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "-${tunnel2}/32"

	atf_check -o save:wg-2.allowed jexec wgtest1 wg show $wg1 allowed-ips
	atf_check grep -q "${tunnel1}/32" wg-2.allowed
	atf_check -s not-exit:0 grep -q "${tunnel2}/32" wg-2.allowed

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "+${tunnel2}/32"

	atf_check -o save:wg-3.allowed jexec wgtest1 wg show $wg1 allowed-ips
	atf_check grep -q "${tunnel1}/32" wg-3.allowed
	atf_check grep -q "${tunnel2}/32" wg-3.allowed

	# Now attempt to add the address yet again to confirm that it's not
	# harmful.
	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "+${tunnel2}/32"

	atf_check -o save:wg-4.allowed -x \
	    "jexec wgtest1 wg show $wg1 allowed-ips | cut -f2 | tr ' ' '\n'"
	atf_check -o match:"2 wg-4.allowed$" wc -l wg-4.allowed

	# Finally, let's try removing an address that we never had at all and
	# confirm that we still have our two addresses.
	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "-${tunnel3}/32"

	atf_check -o save:wg-5.allowed -x \
	    "jexec wgtest1 wg show $wg1 allowed-ips | cut -f2 | tr ' ' '\n'"
	atf_check cmp -s wg-4.allowed wg-5.allowed
}

wg_allowedip_incremental_cleanup()
{
	vnet_cleanup
}

atf_test_case "wg_allowedip_incremental_inet6" "cleanup"
wg_allowedip_incremental_inet6_head()
{
	atf_set descr "Add/remove IPv6 allowed-ips from a peer with the +/- incremental syntax"
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_allowedip_incremental_inet6_body()
{
	local pri1 pri2 pub1 pub2 wg1
	local tunnel1 tunnel2

	pri1=$(wg genkey)
	pri2=$(wg genkey)
	pub2=$(echo "$pri2" | wg pubkey)

	tunnel1=2001:db8:1::1
	tunnel2=2001:db8:1::2

	vnet_mkjail wgtest1

	wg1=$(jexec wgtest1 ifconfig wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "${tunnel1}/128"
	atf_check -o save:wg.allowed jexec wgtest1 wg show $wg1 allowed-ips
	atf_check grep -q "${tunnel1}/128" wg.allowed

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "+${tunnel2}/128"
	atf_check -o save:wg-2.allowed jexec wgtest1 wg show $wg1 allowed-ips
	atf_check grep -q "${tunnel1}/128" wg-2.allowed
	atf_check grep -q "${tunnel2}/128" wg-2.allowed

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "-${tunnel1}/128"
	atf_check -o save:wg-3.allowed jexec wgtest1 wg show $wg1 allowed-ips
	atf_check -s not-exit:0 grep -q "${tunnel1}/128" wg-3.allowed
	atf_check grep -q "${tunnel2}/128" wg-3.allowed
}

wg_allowedip_incremental_inet6_cleanup()
{
	vnet_cleanup
}


atf_test_case "wg_allowedip_incremental_stealing" "cleanup"
wg_allowedip_incremental_stealing_head()
{
	atf_set descr "Add/remove allowed-ips from a peer with the +/- incremental syntax to steal"
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_allowedip_incremental_stealing_body()
{
	local pri1 pri2 pri3 pub1 pub2 pub3 wg1
	local regex2 regex3
	local tunnel1 tunnel2

	pri1=$(wg genkey)
	pri2=$(wg genkey)
	pri3=$(wg genkey)
	pub2=$(echo "$pri2" | wg pubkey)
	pub3=$(echo "$pri3" | wg pubkey)

	regex2=$(echo "$pub2" | sed -e 's/[+]/[+]/g')
	regex3=$(echo "$pub3" | sed -e 's/[+]/[+]/g')

	tunnel1=169.254.0.1
	tunnel2=169.254.0.2
	tunnel3=169.254.0.3

	vnet_mkjail wgtest1

	wg1=$(jexec wgtest1 ifconfig wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "${tunnel1}/32,${tunnel2}/32"

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub3 \
	    allowed-ips "${tunnel3}/32"

	# First, confirm that the negative syntax doesn't do anything because
	# we have the wrong peer.
	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "-${tunnel3}/32"

	atf_check -o save:wg.allowed jexec wgtest1 wg show $wg1 allowed-ips
	atf_check grep -Eq "^${regex3}.+${tunnel3}/32" wg.allowed

	# Next, steal it with an incremental move and check that it moved.
	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer $pub2 \
	    allowed-ips "+${tunnel3}/32"

	atf_check -o save:wg-2.allowed jexec wgtest1 wg show $wg1 allowed-ips

	atf_check grep -Eq "^${regex2}.+${tunnel3}/32" wg-2.allowed
	atf_check grep -Evq "^${regex3}.+${tunnel3}/32" wg-2.allowed
}

wg_allowedip_incremental_stealing_cleanup()
{
	vnet_cleanup
}

atf_test_case "wg_endpoint_change" "cleanup"
wg_endpoint_change_head()
{
	atf_set descr 'Changing a peer endpoint selects a new source address'
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_endpoint_change_body()
{
	local epair1 epair2 pri1 pri2 pub1 pub2 wg1 wg2
	local tunnel1 tunnel2

	pri1=$(wg genkey)
	pri2=$(wg genkey)

	tunnel1=169.254.0.1
	tunnel2=169.254.0.2

	vnet_init

	epair1=$(vnet_mkepair)
	epair2=$(vnet_mkepair)

	vnet_mkjail wgtest1 ${epair1}a ${epair2}a
	vnet_mkjail wgtest2 ${epair1}b ${epair2}b

	ifconfig -j wgtest1 ${epair1}a 192.168.2.1/24 up
	ifconfig -j wgtest2 ${epair1}b 192.168.2.2/24 up
	ifconfig -j wgtest1 ${epair2}a 192.168.3.1/24 up
	ifconfig -j wgtest2 ${epair2}b 192.168.3.2/24 up
	ifconfig -j wgtest1 ${epair2}a inet6 2001:db8:3::1/64 no_dad
	ifconfig -j wgtest2 ${epair2}b inet6 2001:db8:3::2/64 no_dad

	wg1=$(ifconfig -j wgtest1 wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 listen-port 12345 \
	    private-key /dev/stdin
	pub1=$(jexec wgtest1 wg show $wg1 public-key)
	wg2=$(ifconfig -j wgtest2 wg create)
	echo "$pri2" | jexec wgtest2 wg set $wg2 listen-port 12345 \
	    private-key /dev/stdin
	pub2=$(jexec wgtest2 wg show $wg2 public-key)

	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer "$pub2" \
	    endpoint 192.168.2.2:12345 allowed-ips ${tunnel2}/32
	atf_check -s exit:0 \
	    ifconfig -j wgtest1 $wg1 inet ${tunnel1}/24 up
	atf_check -s exit:0 \
	    jexec wgtest2 wg set $wg2 peer "$pub1" \
	    allowed-ips ${tunnel1}/32
	atf_check -s exit:0 \
	    ifconfig -j wgtest2 $wg2 inet ${tunnel2}/24 up

	# Generous timeout since the handshake takes some time.
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 -t 5 $tunnel2
	atf_check -s exit:0 -o match:"192\.168\.2\.1:12345$" \
	    jexec wgtest2 wg show $wg2 endpoints

	# The second jail learns the first jail's endpoint from the source
	# address of the packets it receives.
	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer "$pub2" endpoint 192.168.3.2:12345
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 -t 5 $tunnel2
	atf_check -s exit:0 -o match:"192\.168\.3\.1:12345$" \
	    jexec wgtest2 wg show $wg2 endpoints

	# Changing the address family shouldn't lose any packets.
	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer "$pub2" \
	    endpoint "[2001:db8:3::2]:12345"
	atf_check -s exit:0 -o ignore jexec wgtest1 ping -c 1 -t 5 $tunnel2
	atf_check -s exit:0 -o match:"\[2001:db8:3::1\]:12345$" \
	    jexec wgtest2 wg show $wg2 endpoints
}

wg_endpoint_change_cleanup()
{
	vnet_cleanup
}

# Create an interface for the BPF tests, with a peer that doesn't exist.
wg_bpf_setup()
{
	local pri1 pub2

	pri1=$(wg genkey)
	pub2=$(wg genkey | wg pubkey)

	vnet_init
	vnet_mkjail wgtest1
	ifconfig -j wgtest1 lo0 inet 127.0.0.1/8 up

	wg1=$(ifconfig -j wgtest1 wg create)
	echo "$pri1" | jexec wgtest1 wg set $wg1 listen-port 12345 \
	    private-key /dev/stdin
	atf_check -s exit:0 \
	    jexec wgtest1 wg set $wg1 peer "$pub2" \
	    endpoint 127.0.0.1:12346 allowed-ips 169.254.0.2/32
	atf_check -s exit:0 \
	    ifconfig -j wgtest1 $wg1 inet 169.254.0.1/24 up

	# An ICMP echo request from 169.254.0.1 to 169.254.0.2, generated using
	# scapy (see bpf_write.c):
	#	IP(src="169.254.0.1", dst="169.254.0.2", id=0)/ICMP()
	packet=4500001c00000000400126e2a9fe0001a9fe00020800f7ff00000000
}

atf_test_case "wg_bpf_feedback" "cleanup"
wg_bpf_feedback_head()
{
	atf_set descr 'Write to a wg(4) interface using bpf(4) with feedback enabled'
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_bpf_feedback_body()
{
	local packet wg1

	wg_bpf_setup

	atf_check -s exit:0 \
	    jexec wgtest1 $(atf_get_srcdir)/bpf_write -f $wg1 inet $packet
	atf_check -s exit:0 -o match:'"received-errors": *0,' \
	    jexec wgtest1 netstat -I $wg1 --libxo json
}

wg_bpf_feedback_cleanup()
{
	vnet_cleanup
}

atf_test_case "wg_bpf_af_mismatch" "cleanup"
wg_bpf_af_mismatch_head()
{
	atf_set descr 'Write to a wg(4) interface using bpf(4) with the wrong address family'
	atf_set require.user root
	atf_set require.kmods if_wg
}

wg_bpf_af_mismatch_body()
{
	local packet wg1

	wg_bpf_setup

	atf_check -s exit:0 \
	    jexec wgtest1 $(atf_get_srcdir)/bpf_write $wg1 inet $packet
	atf_check -s exit:1 -e match:"Address family not supported" \
	    jexec wgtest1 $(atf_get_srcdir)/bpf_write $wg1 inet6 $packet
}

wg_bpf_af_mismatch_cleanup()
{
	vnet_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case "wg_basic"
	atf_add_test_case "wg_basic_crossaf"
	atf_add_test_case "wg_basic_netmap"
	atf_add_test_case "wg_key_peerdev_shared"
	atf_add_test_case "wg_key_peerdev_makeshared"
	atf_add_test_case "wg_vnet_parent_routing"
	atf_add_test_case "wg_allowedip_incremental"
	atf_add_test_case "wg_allowedip_incremental_inet6"
	atf_add_test_case "wg_allowedip_incremental_stealing"
	atf_add_test_case "wg_endpoint_change"
	atf_add_test_case "wg_bpf_feedback"
	atf_add_test_case "wg_bpf_af_mismatch"
}

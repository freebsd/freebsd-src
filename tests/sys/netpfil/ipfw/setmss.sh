#
# Copyright (c) 2026 Advanced Micro Devices, Inc.
#
# SPDX-License-Identifier: BSD-2-Clause
#

. $(atf_get_srcdir)/../common/utils.subr

# Verify that the tcp-setmss eaction clamps the MSS in a TCP SYN.

setmss_test()
{
	af=$1
	src=$2
	dst=$3
	plen=$4

	firewall_init ipfw

	epair=$(vnet_mkepair)
	vnet_mkjail srv ${epair}b
	if [ ${af} = "inet" ]; then
		ifconfig ${epair}a inet ${src}/${plen} up
		jexec srv ifconfig ${epair}b inet ${dst}/${plen} up
	else
		ifconfig ${epair}a inet6 ${src}/${plen} up no_dad -ifdisabled
		jexec srv ifconfig ${epair}b inet6 ${dst}/${plen} up no_dad \
		    -ifdisabled
	fi

	firewall_config srv ipfw ipfw \
	    "ipfw -q add 100 tcp-setmss 1400 tcp from any to any out"

	# Start a listener in the jail.
	jexec srv nc -l ${dst} 9999 &
	sleep 1

	# Capture the SYN-ACK to check the MSS.
	tcpdump -c 2 -n -i ${epair}a -w setmss.pcap tcp &
	sleep 1

	echo x | nc -w 2 ${dst} 9999
	sleep 2

	# Extract the MSS from the SYN-ACK.
	mss=$(tcpdump -n -r setmss.pcap 2>/dev/null |
	    sed -n 's/.*Flags \[S\.\].*mss \([0-9]*\).*/\1/p')

	atf_check test -n "${mss}"
	atf_check test "${mss}" -le 1400
}

atf_test_case "setmss4" "cleanup"
setmss4_head()
{
	atf_set descr 'tcp-setmss clamps MSS in SYN-ACK, IPv4'
	atf_set require.user root
	atf_set require.kmods ipfw ipfw_pmod
}

setmss4_body()
{
	setmss_test inet 192.0.2.1 192.0.2.2 24
}

setmss4_cleanup()
{
	firewall_cleanup ipfw
}

atf_test_case "setmss6" "cleanup"
setmss6_head()
{
	atf_set descr 'tcp-setmss clamps MSS in SYN-ACK, IPv6'
	atf_set require.user root
	atf_set require.kmods ipfw ipfw_pmod
}

setmss6_body()
{
	setmss_test inet6 2001:db8:42::1 2001:db8:42::2 64
}

setmss6_cleanup()
{
	firewall_cleanup ipfw
}

# Verify that rules after a tcp-setmss eaction still match.
# The eaction runs ipfw_run_eaction() which may reallocate the mbuf;
# ipfw_chk must refresh its cached pointers before evaluating
# subsequent rules.
setmss_chain_test()
{
	af=$1
	src=$2
	dst=$3
	plen=$4

	firewall_init ipfw

	epair=$(vnet_mkepair)
	vnet_mkjail srv ${epair}b
	if [ ${af} = "inet" ]; then
		ifconfig ${epair}a inet ${src}/${plen} up
		jexec srv ifconfig ${epair}b inet ${dst}/${plen} up
	else
		ifconfig ${epair}a inet6 ${src}/${plen} up no_dad -ifdisabled
		jexec srv ifconfig ${epair}b inet6 ${dst}/${plen} up no_dad \
		    -ifdisabled
	fi

	firewall_config srv ipfw ipfw \
	    "ipfw -q add 100 tcp-setmss 1400 tcp from any to any setup" \
	    "ipfw -q add 200 count tcp from ${src} to any in"

	jexec srv nc -l ${dst} 9999 &
	sleep 1
	echo x | nc -w 2 ${dst} 9999
	sleep 2

	# Rule 200 must have counted the packets that passed through
	# the eaction in rule 100.
	count=$(jexec srv ipfw show 200 | awk '{ print $2 }')
	atf_check test "${count}" -gt 0
}

atf_test_case "setmss_chain4" "cleanup"
setmss_chain4_head()
{
	atf_set descr 'rules after tcp-setmss eaction still match, IPv4'
	atf_set require.user root
	atf_set require.kmods ipfw ipfw_pmod
}

setmss_chain4_body()
{
	setmss_chain_test inet 192.0.2.1 192.0.2.2 24
}

setmss_chain4_cleanup()
{
	firewall_cleanup ipfw
}

# Send a SYN with TCP options but no MSS option in two IPv4 fragments,
# reassembled by a reass rule in front of tcp-setmss.  The reassembled
# chain does not fit in its first mbuf, so tcp-setmss replaces the
# mbuf, finds no MSS and lets rule processing continue.  The tcpoptions
# rule after it pulls up the TCP header again and must use the new
# mbuf.
setmss_nomss_send()
{
	python3 - "$@" <<'EOF'
import logging
import sys

logging.getLogger("scapy").setLevel(logging.CRITICAL)
import scapy.all as sp

iface, dmac, src, dst = sys.argv[1:5]
count = int(sys.argv[5])

opts = [("NOP", None), ("WScale", 7), ("SAckOK", b""), ("NOP", None),
    ("NOP", None)]
pkts = []
for i in range(count):
    syn = sp.IP(src=src, dst=dst, id=1000 + i) / \
        sp.TCP(sport=2000 + i, dport=9, flags="S", options=opts) / \
        sp.Raw(b"\0" * 108)
    for f in sp.fragment(syn, fragsize=72):
        pkts.append(sp.Ether(dst=dmac) / f)
sp.sendp(pkts, iface=iface, verbose=False)
EOF
}

atf_test_case "setmss_chain_nomss4" "cleanup"
setmss_chain_nomss4_head()
{
	atf_set descr 'rules after tcp-setmss see a replaced mbuf, SYN without MSS'
	atf_set require.user root
	atf_set require.kmods ipfw ipfw_pmod
	atf_set require.progs python3 scapy
}

setmss_chain_nomss4_body()
{
	firewall_init ipfw

	epair=$(vnet_mkepair)
	vnet_mkjail rcv ${epair}b
	ifconfig ${epair}a inet 192.0.2.1/24 up
	jexec rcv ifconfig ${epair}b inet 192.0.2.2/24 up
	dmac=$(jexec rcv ifconfig ${epair}b ether | awk '/ether/ { print $2 }')

	firewall_config rcv ipfw ipfw \
	    "ipfw -q add 100 reass ip from any to any in" \
	    "ipfw -q add 200 tcp-setmss 1400 tcp from any to any in" \
	    "ipfw -q add 300 count tcp from any to any tcpoptions !mss in"

	setmss_nomss_send ${epair}a ${dmac} 192.0.2.1 192.0.2.2 10

	for i in $(seq 50); do
		count=$(jexec rcv ipfw show 300 | awk '{ print $2 }')
		[ "${count}" = 10 ] && break
		sleep 0.1
	done
	atf_check_equal 10 "${count}"
}

setmss_chain_nomss4_cleanup()
{
	firewall_cleanup ipfw
}

atf_init_test_cases()
{
	atf_add_test_case "setmss4"
	atf_add_test_case "setmss6"
	atf_add_test_case "setmss_chain4"
	atf_add_test_case "setmss_chain_nomss4"
}

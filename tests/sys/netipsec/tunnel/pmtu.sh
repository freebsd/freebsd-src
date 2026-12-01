
. $(atf_get_srcdir)/utils.subr

# A plain ESP tunnel over IPv6, with a path MTU of 1300 between the
# gateways: less than IPV6_MMTU is left once the estimated IPsec headers
# are taken off.  A forwarded packet of 1280 bytes must get through, as the
# outer packet can be fragmented, and a larger one must be answered with a
# Packet Too Big for 1280, as senders ignore one for less.
atf_test_case "ptb_floor_v6" "cleanup"
ptb_floor_v6_head()
{
	atf_set descr 'The PMTU check does not ask for less than the IPv6 minimum MTU'
	atf_set require.user root
}
ptb_floor_v6_body()
{
	ist_init
	ist_labsetup
	atf_check -s exit:0 jexec ipsecA ifconfig ${epair_PUB_A}a mtu 1300
	atf_check -s exit:0 jexec router ifconfig ${epair_PUB_A}b mtu 1300
	atf_check -s exit:0 jexec router ifconfig ${epair_PUB_B}b mtu 1300
	atf_check -s exit:0 jexec ipsecB ifconfig ${epair_PUB_B}a mtu 1300
	ist_v6_setup
	ist_setkey ipsecA out 6 aes-gcm-16 "12345678901234567890"
	atf_check -s exit:0 -o ignore jexec ipsecA setkey -f ${TMPDIR}/ipsec.ipsecA.conf
	ist_setkey ipsecB in 6 aes-gcm-16 "12345678901234567890"
	atf_check -s exit:0 -o ignore jexec ipsecB setkey -f ${TMPDIR}/ipsec.ipsecB.conf

	atf_check -s exit:0 -o ignore \
	    jexec hostA ping -6 -c 3 -i 0.2 -s 1232 2001:db8:45::1
	# Without -u, ping -6 fragments to the minimum IPv6 MTU.
	atf_check -s exit:2 -o match:"Packet too big mtu = 1280" \
	    jexec hostA ping -6 -c 1 -t 2 -u -v -s 1352 2001:db8:45::1
}
ptb_floor_v6_cleanup()
{
	ist_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case "ptb_floor_v6"
}

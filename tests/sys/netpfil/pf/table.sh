#
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright (c) 2020 Mark Johnston <markj@FreeBSD.org>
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

. $(atf_get_srcdir)/utils.subr

TABLE_STATS_ZERO_REGEXP='Packets: 0[[:space:]]*Bytes: 0[[:space:]]'
TABLE_STATS_NONZERO_REGEXP='Packets: [1-9][0-9]*[[:space:]]*Bytes: [1-9][0-9]*[[:space:]]'

atf_test_case "v4_counters" "cleanup"
v4_counters_head()
{
	atf_set descr 'Verify per-address counters for v4'
	atf_set require.user root
}

v4_counters_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> counters { 192.0.2.1 }" \
	    "block all" \
	    "pass in from <foo> to any" \
	    "pass out from any to <foo>" \
	    "set skip on lo"

	atf_check -s exit:0 -o ignore ping -c 3 192.0.2.2

	atf_check -s exit:0 -e ignore \
	    -o match:'In/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'Out/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -T show -vv
}

v4_counters_cleanup()
{
	pft_cleanup
}

atf_test_case "v6_counters" "cleanup"
v6_counters_head()
{
	atf_set descr 'Verify per-address counters for v6'
	atf_set require.user root
}

v6_counters_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a inet6 2001:db8:42::1/64 up no_dad -ifdisabled

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b inet6 2001:db8:42::2/64 up no_dad
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo6> counters { 2001:db8:42::1 }" \
	    "block all" \
	    "pass in from <foo6> to any" \
	    "pass out from any to <foo6>" \
	    "set skip on lo"

	atf_check -s exit:0 -o ignore ping -6 -c 3 2001:db8:42::2

	atf_check -s exit:0 -e ignore \
	    -o match:'In/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'Out/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo6 -T show -vv
}

v6_counters_cleanup()
{
	pft_cleanup
}

atf_test_case "match_counters" "cleanup"
match_counters_head()
{
	atf_set descr 'Test that counters for tables in match rules work'
	atf_set require.user root
}

match_counters_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> counters { 192.0.2.1 }" \
	    "pass all" \
	    "match in from <foo> to any" \
	    "match out from any to <foo>" \
	    "set skip on lo"

	atf_check -s exit:0 -o ignore ping -c 3 192.0.2.2

	atf_check -s exit:0 -e ignore \
	    -o match:'In/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'Out/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -T show -vv
}

match_counters_cleanup()
{
	pft_cleanup
}

atf_test_case "zero_one" "cleanup"
zero_one_head()
{
	atf_set descr 'Test zeroing a single address in a table'
	atf_set require.user root
}

pft_cleared_ctime()
{
	jexec "$1" pfctl -t "$2" -vvT show | awk -v ip="$3" '
	  ($1 == ip) { m = 1 }
	  ($1 == "Cleared:" && m) {
	    sub("[[:space:]]*Cleared:[[:space:]]*", ""); print; exit }'
}

ctime_to_unixtime()
{
	# NB: it's not TZ=UTC, it's TZ=/etc/localtime
	date -jf '%a %b %d %H:%M:%S %Y' "$1" '+%s'
}

zero_one_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up
	ifconfig ${epair_send}a inet alias 192.0.2.3/24

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> counters { 192.0.2.1, 192.0.2.3 }" \
	    "block all" \
	    "pass in from <foo> to any" \
	    "pass out from any to <foo>" \
	    "set skip on lo"

	atf_check -s exit:0 -o ignore ping -c 3 -S 192.0.2.1 192.0.2.2
	atf_check -s exit:0 -o ignore ping -c 3 -S 192.0.2.3 192.0.2.2

	jexec alcatraz pfctl -t foo -T show -vv

	atf_check -s exit:0 -e ignore \
	    -o match:'Addresses:   2' \
	    jexec alcatraz pfctl -vvsTables

	atf_check -s exit:0 -e ignore \
	    -o match:'In/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'Out/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -T show -vv

	local uniq base ts1 ts3
	uniq=`jexec alcatraz pfctl -t foo -vvT show | sort -u | grep -c Cleared`
	atf_check_equal 1 "$uniq" # time they were added

	base=`pft_cleared_ctime alcatraz foo 192.0.2.1`

	atf_check -s exit:0 -e ignore \
	    jexec alcatraz pfctl -t foo -T zero 192.0.2.3

	ts1=`pft_cleared_ctime alcatraz foo 192.0.2.1`
	atf_check_equal "$base" "$ts1"

	ts3=`pft_cleared_ctime alcatraz foo 192.0.2.3`
	atf_check test "$ts1" != "$ts3"

	ts1=`ctime_to_unixtime "$ts1"`
	ts3=`ctime_to_unixtime "$ts3"`
	atf_check test $(( "$ts3" - "$ts1" )) -lt 10 # (3 pings * 2) + epsilon
	atf_check test "$ts1" -lt "$ts3"

	# We now have a zeroed and a non-zeroed counter, so both patterns
	# should match
	atf_check -s exit:0 -e ignore \
	    -o match:'In/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -T show -vv
}

zero_one_cleanup()
{
	pft_cleanup
}

atf_test_case "zero_all" "cleanup"
zero_all_head()
{
	atf_set descr 'Test zeroing all table entries'
	atf_set require.user root
}

zero_all_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up
	ifconfig ${epair_send}a inet alias 192.0.2.3/24

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> counters { 192.0.2.1, 192.0.2.3 }" \
	    "block all" \
	    "pass in from <foo> to any" \
	    "pass out from any to <foo>" \
	    "set skip on lo"

	atf_check -s exit:0 -o ignore ping -c 3 -S 192.0.2.1 192.0.2.2
	atf_check -s exit:0 -o ignore ping -c 3 -S 192.0.2.3 192.0.2.2

	jexec alcatraz pfctl -t foo -T show -vv
	atf_check -s exit:0 -e ignore \
	    -o match:'In/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'Out/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -T show -vv

	atf_check -s exit:0 -e ignore \
	    jexec alcatraz pfctl -t foo -T zero

	jexec alcatraz pfctl -t foo -T show -vv
	atf_check -s exit:0 -e ignore \
	    -o match:'In/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -T show -vv
}

zero_all_cleanup()
{
	pft_cleanup
}

atf_test_case "zero_twice" "cleanup"
zero_twice_head()
{
	atf_set descr 'Test zeroing an address that is given twice'
	atf_set require.user root
	atf_set timeout 30
}

zero_twice_body()
{
	pft_init

	vnet_mkjail alcatraz
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> counters { 192.0.2.1, 192.0.2.3 }" \
	    "pass in from <foo> to any"

	# This used to hang the kernel with the rules lock held:
	# pfr_clr_astats() put the entry on its work queue twice.
	atf_check -s exit:0 -e "match:1/2 addresses cleared." \
	    jexec alcatraz pfctl -t foo -T zero 192.0.2.1 192.0.2.1
	atf_check -s exit:0 -e "match:2/4 addresses cleared." \
	    jexec alcatraz pfctl -t foo -T zero 192.0.2.3 192.0.2.1 \
	    192.0.2.3 192.0.2.5
}

zero_twice_cleanup()
{
	pft_cleanup
}

atf_test_case "reset_nonzero" "cleanup"
reset_nonzero_head()
{
	atf_set descr 'Test zeroing an address with non-zero counters'
	atf_set require.user root
}

reset_nonzero_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up
	ifconfig ${epair_send}a inet alias 192.0.2.3/24

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> counters { 192.0.2.1, 192.0.2.3 }" \
	    "table <bar> counters { }" \
	    "block all" \
	    "pass in from <foo> to any" \
	    "pass out from any to <foo>" \
	    "pass on notReallyAnIf from <bar> to <bar>" \
	    "set skip on lo"

	# Nonexisting table can't be reset, following `-T show`.
	atf_check -o ignore \
	    -s not-exit:0 \
	    -e inline:"pfctl: Table does not exist.\n" \
	    jexec alcatraz pfctl -t nonexistent -T reset

	atf_check -o ignore \
	    -s exit:0 \
	    -e inline:"0/0 stats cleared.\n" \
	    jexec alcatraz pfctl -t bar -T reset

	# No-op is a valid operation.
	atf_check -s exit:0 \
	    -e inline:"0/2 stats cleared.\n" \
	    jexec alcatraz pfctl -t foo -T reset

	atf_check -s exit:0 -o ignore ping -c 3 -S 192.0.2.3 192.0.2.2

	atf_check -s exit:0 -e ignore \
	    -o match:'In/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -vvT show

	local clrd uniq
	clrd=`jexec alcatraz pfctl -t foo -vvT show | grep -c Cleared`
	uniq=`jexec alcatraz pfctl -t foo -vvT show | sort -u | grep -c Cleared`
	atf_check_equal "$clrd" 2
	atf_check_equal "$uniq" 1 # time they were added

	atf_check -s exit:0 -e ignore \
	    -e inline:"1/2 stats cleared.\n" \
	    jexec alcatraz pfctl -t foo -T reset

	clrd=`jexec alcatraz pfctl -t foo -vvT show | grep -c Cleared`
	uniq=`jexec alcatraz pfctl -t foo -vvT show | sort -u | grep -c Cleared`
	atf_check_equal "$clrd" 2
	atf_check_equal "$uniq" 2 # 192.0.2.3 should get new timestamp

	atf_check -s exit:0 -e ignore \
	    -o not-match:'In/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o not-match:'Out/Pass:.*'"$TABLE_STATS_NONZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -vvT show
}

reset_nonzero_cleanup()
{
	pft_cleanup
}

atf_test_case "pr251414" "cleanup"
pr251414_head()
{
	atf_set descr 'Test PR 251414'
	atf_set require.user root
}

pr251414_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
		"pass all" \
		"table <tab> { self }" \
		"pass in log to <tab>"

	pft_set_rules noflush alcatraz \
		"pass all" \
		"table <tab> counters { self }" \
		"pass in log to <tab>"

	atf_check -s exit:0 -o ignore ping -c 3 192.0.2.2

	jexec alcatraz pfctl -t tab -T show -vv
}

pr251414_cleanup()
{
	pft_cleanup
}

atf_test_case "automatic" "cleanup"
automatic_head()
{
	atf_set descr "Test automatic - optimizer generated - tables"
	atf_set require.user root
}

automatic_body()
{
	pft_init

	epair=$(vnet_mkepair)
	ifconfig ${epair}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair}b
	jexec alcatraz ifconfig ${epair}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
		"block in" \
		"pass in proto icmp from 192.0.2.1" \
		"pass in proto icmp from 192.0.2.3" \
		"pass in proto icmp from 192.0.2.4" \
		"pass in proto icmp from 192.0.2.5" \
		"pass in proto icmp from 192.0.2.6" \
		"pass in proto icmp from 192.0.2.7" \
		"pass in proto icmp from 192.0.2.8" \
		"pass in proto icmp from 192.0.2.9"

	atf_check -s exit:0 -o ignore ping -c 1 192.0.2.2
}

automatic_cleanup()
{
	pft_cleanup
}

atf_test_case "network" "cleanup"
network_head()
{
	atf_set descr 'Test <ifgroup>:network'
	atf_set require.user root
}

network_body()
{
	pft_init

	epair=$(vnet_mkepair)
	ifconfig ${epair}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair}b
	jexec alcatraz ifconfig ${epair}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
		"table <allow> const { epair:network }"\
		"block in" \
		"pass in from <allow>"

	atf_check -s exit:0 -o ignore ping -c 1 192.0.2.2
}

network_cleanup()
{
	pft_cleanup
}

atf_test_case "pr259689" "cleanup"
pr259689_head()
{
	atf_set descr 'Test PR 259689'
	atf_set require.user root
}

pr259689_body()
{
	pft_init

	vnet_mkjail alcatraz
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "pass in" \
	    "block in inet from { 1.1.1.1, 1.1.1.2, 2.2.2.2, 2.2.2.3, 4.4.4.4, 4.4.4.5 }"

	atf_check -o match:'block drop in inet from <__automatic_.*:6> to any' \
	    -e ignore \
	    jexec alcatraz pfctl -sr -vv
}

pr259689_cleanup()
{
	pft_cleanup
}

atf_test_case "precreate" "cleanup"
precreate_head()
{
	atf_set descr 'Test creating a table without counters, then loading rules that add counters'
	atf_set require.user root
}

precreate_body()
{
	pft_init

	vnet_mkjail alcatraz

	jexec alcatraz pfctl -t foo -T add 192.0.2.1
	jexec alcatraz pfctl -t foo -T show

	pft_set_rules noflush alcatraz \
		"table <foo> counters persist" \
		"pass in from <foo>"

	# Expect all counters to be zero
	atf_check -s exit:0 -e ignore \
	    -o match:'In/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'In/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Block:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    -o match:'Out/Pass:.*'"$TABLE_STATS_ZERO_REGEXP" \
	    jexec alcatraz pfctl -t foo -T show -vv

}

precreate_cleanup()
{
	pft_cleanup
}

atf_test_case "anchor" "cleanup"
anchor_head()
{
	atf_set descr 'Test tables in anchors'
	atf_set require.user root
}

anchor_body()
{
	pft_init

	epair=$(vnet_mkepair)
	ifconfig ${epair}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair}b
	jexec alcatraz ifconfig ${epair}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	(echo "table <testtable> persist"
	 echo "block in quick from <testtable> to any"
	) | jexec alcatraz pfctl -a anchorage -f -

	pft_set_rules noflush alcatraz \
		"pass" \
		"anchor anchorage"

	atf_check -s exit:0 -o ignore ping -c 1 192.0.2.2

	# Tables belong to anchors, so this is a different table and won't affect anything
	jexec alcatraz pfctl -t testtable -T add 192.0.2.1
	atf_check -s exit:0 -o ignore ping -c 1 192.0.2.2

	# But when we add the address to the table in the anchor it does block traffic
	jexec alcatraz pfctl -a anchorage -t testtable -T add 192.0.2.1
	atf_check -s exit:2 -o ignore ping -c 1 192.0.2.2
}

anchor_cleanup()
{
	pft_cleanup
}

atf_test_case "anchor_slash" "cleanup"
anchor_slash_head()
{
	atf_set descr 'Test tables in anchors with empty path components'
	atf_set require.user root
}

anchor_slash_body()
{
	pft_init

	atf_check -s exit:0 -e ignore \
	    pfctl -a foo/bar -t t1 -T add 192.0.2.1
	atf_check -s exit:0 -e ignore -o match:"192.0.2.1" \
	    pfctl -a /foo/bar -t t1 -T show

	atf_check -s not-exit:0 -e ignore \
	    pfctl -a foo/bar/ -t t2 -T add 192.0.2.2
	atf_check -s not-exit:0 -e ignore \
	    pfctl -a foo//bar -t t3 -T add 192.0.2.3

	# Used to trip the corruption check in pfr_get_tables()
	atf_check -s exit:0 -e ignore -o inline:"t1@foo/bar\n" \
	    pfctl -a foo/bar -sT
}

anchor_slash_cleanup()
{
	pft_cleanup
}

atf_test_case "flush" "cleanup"
flush_head()
{
	atf_set descr 'Test flushing addresses from tables'
	atf_set require.user root
}

flush_body()
{
	pft_init

	vnet_mkjail alcatraz

	atf_check -s exit:0 -e match:"1/1 addresses added." \
	    jexec alcatraz pfctl -t foo -T add 1.2.3.4
	atf_check -s exit:0 -o match:"   1.2.3.4" \
	    jexec alcatraz pfctl -t foo -T show
	atf_check -s exit:0 -e match:"1 addresses deleted." \
	    jexec alcatraz pfctl -t foo -T flush
	atf_check -s exit:0 -o not-match:"1.2.3.4" \
	    jexec alcatraz pfctl -t foo -T show
}

flush_cleanup()
{
	pft_cleanup
}

atf_test_case "large" "cleanup"
large_head()
{
	atf_set descr 'Test loading a large list of addresses'
	atf_set require.user root
}

large_body()
{
	pft_init
	pwd=$(pwd)

	vnet_mkjail alcatraz

	for i in `seq 1 255`; do
		for j in `seq 1 255`; do
			echo "1.2.${i}.${j}" >> ${pwd}/foo.lst
		done
	done
	expected=$(wc -l foo.lst | awk '{ print $1; }')

	jexec alcatraz pfctl -e
	pft_set_rules alcatraz \
		"table <foo>" \
		"pass in from <foo>" \
		"pass"

	atf_check -s exit:0 \
	    -e match:"${expected}/${expected} addresses added." \
	    jexec alcatraz pfctl -t foo -T add -f ${pwd}/foo.lst
	actual=$(jexec alcatraz pfctl -t foo -T show | wc -l | awk '{ print $1; }')
	if [ $actual -ne $expected ]; then
		atf_fail "Unexpected number of table entries $expected $acual"
	fi

	# The second pass should work too, but confirm we've inserted everything
	atf_check -s exit:0 \
	    -e match:"0/${expected} addresses added." \
	    jexec alcatraz pfctl -t foo -T add -f ${pwd}/foo.lst

	echo '42.42.42.42' >> ${pwd}/foo.lst
	expected=$((${expected} + 1))

	# And we can also insert one additional address
	atf_check -s exit:0 \
	    -e match:"1/${expected} addresses added." \
	    jexec alcatraz pfctl -t foo -T add -f ${pwd}/foo.lst

	# Try to delete one address
	atf_check -s exit:0 \
	    -e match:"1/1 addresses deleted." \
	    jexec alcatraz pfctl -t foo -T delete 42.42.42.42
	# And again, for the same address
	atf_check -s exit:0 \
	    -e match:"0/1 addresses deleted." \
	    jexec alcatraz pfctl -t foo -T delete 42.42.42.42
}

large_cleanup()
{
	pft_cleanup
}

atf_test_case "show_recursive" "cleanup"
show_recursive_head()
{
	atf_set descr 'Test displaying tables in every anchor'
	atf_set require.user root
}

show_recursive_body()
{
	pft_init

	vnet_mkjail alcatraz

	pft_set_rules alcatraz \

	(echo "table <bar> persist"
	 echo "block in quick from <bar> to any"
	) | jexec alcatraz pfctl -a anchorage -f -

	pft_set_rules noflush alcatraz \
	    "table <foo> counters { 192.0.2.1 }" \
	    "pass in from <foo>" \
	    "anchor anchorage"

	jexec alcatraz pfctl -sr -a "*"

	atf_check -s exit:0 -e ignore -o match:'-pa-r--	bar@anchorage' \
	    jexec alcatraz pfctl -v -a "*" -sT
	atf_check -s exit:0 -e ignore -o match:'--a-r-C	foo' \
	    jexec alcatraz pfctl -v -a "*" -sT
}

show_recursive_cleanup()
{
	pft_cleanup
}

atf_test_case "in_anchor" "cleanup"
in_anchor_head()
{
	atf_set descr 'Test declaring tables in anchors'
	atf_set require.user root
}

in_anchor_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up

	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "block all" \
	    "anchor \"foo\" {\n
	        table <bar> counters { 192.0.2.1 }\n
	        pass in from <bar>\n
	    }\n"

	atf_check -s exit:0 -o ignore ping -c 3 192.0.2.2

	jexec alcatraz pfctl -sr -a "*" -vv
	jexec alcatraz pfctl -sT -a "*" -vv
}

in_anchor_cleanup()
{
	pft_cleanup
}

atf_test_case "replace" "cleanup"
replace_head()
{
	atf_set descr 'Test table replace command'
	atf_set require.user root
}

replace_body()
{
	pft_init
	pwd=$(pwd)

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> counters { 192.0.2.1 }" \
	    "block all" \
	    "pass in from <foo> to any" \
	    "pass out from any to <foo>" \
	    "set skip on lo"

	atf_check -s exit:0 -o ignore ping -c 3 192.0.2.2

	# Replace the address
	atf_check -s exit:0 -e "match:1 addresses added." -e "match:1 addresses deleted." \
	    jexec alcatraz pfctl -t foo -T replace 192.0.2.3
	atf_check -s exit:0 -o "match:192.0.2.3" \
	    jexec alcatraz pfctl -t foo -T show
	atf_check -s exit:2 -o ignore ping -c 3 192.0.2.2

	# Negated address
	atf_check -s exit:0 -e "match:1 addresses changed." \
	    jexec alcatraz pfctl -t foo -T replace "!192.0.2.3"

	# Now add 500 addresses
	for i in `seq 1 2`; do
		for j in `seq 1 250`; do
			echo "1.${i}.${j}.1" >> ${pwd}/foo.lst
		done
	done
	atf_check -s exit:0 -e "match:500 addresses added." -e "match:1 addresses deleted." \
	    jexec alcatraz pfctl -t foo -T replace -f ${pwd}/foo.lst

	atf_check -s exit:0 -o "not-match:192.0.2.3" \
	    jexec alcatraz pfctl -t foo -T show

	# Loading the same list produces no changes.
	atf_check -s exit:0 -e "match:no changes." \
	    jexec alcatraz pfctl -t foo -T replace -f ${pwd}/foo.lst
}

replace_cleanup()
{
	pft_cleanup
}

atf_test_case "replace_verbose" "cleanup"
replace_verbose_head()
{
	atf_set descr 'Test table replace command, asked to be verbose'
	atf_set require.user root
}

replace_verbose_body()
{
	pft_init

	vnet_mkjail alcatraz
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> { 192.0.2.1, 192.0.2.2 }" \
	    "pass in from <foo> to any"

	# This used to panic: pfr_set_addrs() dereferenced a NULL size2
	# when asked for feedback over netlink.
	atf_check -s exit:0 -e "match:1 addresses added." \
	    -e "match:1 addresses deleted." \
	    jexec alcatraz pfctl -v -t foo -T replace 192.0.2.2 192.0.2.3
	atf_check -s exit:0 -o "match:192.0.2.2" -o "match:192.0.2.3" \
	    -o "not-match:192.0.2.1" \
	    jexec alcatraz pfctl -t foo -T show
}

replace_verbose_cleanup()
{
	pft_cleanup
}

atf_test_case "replace_create" "cleanup"
replace_create_head()
{
	atf_set descr 'Test the counts of a replace that creates the table'
	atf_set require.user root
}

replace_create_body()
{
	pft_init
	pwd=$(pwd)

	vnet_mkjail alcatraz
	jexec alcatraz pfctl -e

	# libpfctl used to add the number of addresses to whatever the
	# caller's counter held, which here is the number of tables created.
	atf_check -s exit:0 -e "match:^1 table created\.$" \
	    -e "match:^1 addresses added\.$" \
	    jexec alcatraz pfctl -t foo -T replace 192.0.2.1

	# More than one chunk of addresses.
	for i in `seq 1 2`; do
		for j in `seq 1 150`; do
			echo "1.${i}.${j}.1" >> ${pwd}/bar.lst
		done
	done
	atf_check -s exit:0 -e "match:^1 table created\.$" \
	    -e "match:^300 addresses added\.$" \
	    jexec alcatraz pfctl -t bar -T replace -f ${pwd}/bar.lst
}

replace_create_cleanup()
{
	pft_cleanup
}

atf_test_case "load" "cleanup"
load_head()
{
	atf_set descr 'Test pfctl -T load (PR 291318)'
	atf_set require.user root
}

load_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	echo -e "table <private> persist { 172.16/12 }\nblock\npass in from <private>\n" \
	    | atf_check -s exit:0 jexec alcatraz pfctl -Tload -f -

	atf_check -s exit:0 -o ignore ping -c 3 192.0.2.2

	atf_check -s exit:0 -o not-match:"block" \
	    jexec alcatraz pfctl -sr
	atf_check -s exit:0 -o match:'172.16.0.0/12' \
	    jexec alcatraz pfctl -Tshow -t private
}

load_cleanup()
{
	pft_cleanup
}

atf_test_case "define_large" "cleanup"
define_large_head()
{
	atf_set descr 'Define a table of more addresses than fit in one request'
	atf_set require.user root
}

define_large_body()
{
	pft_init
	pwd=$(pwd)

	vnet_mkjail alcatraz
	jexec alcatraz pfctl -e

	for i in `seq 1 4`; do
		for j in `seq 1 250`; do
			echo "192.0.${i}.${j}" >> ${pwd}/foo.lst
		done
	done
	expected=$(wc -l < ${pwd}/foo.lst | awk '{ print $1; }')

	# libpfctl passes the addresses of a definition to the kernel in
	# chunks of 256.  The kernel used to start the table over with each
	# of them, so that only the last chunk was left.  The second pass
	# redefines a table that is in use, which the kernel commits by
	# merging instead of swapping.
	for pass in 1 2; do
		pft_set_rules noflush alcatraz \
		    "table <foo> persist file \"${pwd}/foo.lst\"" \
		    "pass in from <foo>"
		actual=$(jexec alcatraz pfctl -t foo -T show | wc -l | \
		    awk '{ print $1; }')
		if [ ${actual} -ne ${expected} ]; then
			atf_fail "pass ${pass}: ${actual} of ${expected} addresses"
		fi
	done
	atf_check -s exit:0 -o match:"192.0.1.1" -o match:"192.0.4.250" \
	    jexec alcatraz pfctl -t foo -T show

	# The tables of an anchor are defined after its rules were loaded,
	# by another path through pfctl.
	pft_set_rules alcatraz \
	    "anchor \"bar\" {" \
	    "	table <baz> persist file \"${pwd}/foo.lst\"" \
	    "	pass in from <baz>" \
	    "}"
	actual=$(jexec alcatraz pfctl -a bar -t baz -T show | wc -l | \
	    awk '{ print $1; }')
	if [ ${actual} -ne ${expected} ]; then
		atf_fail "anchor: ${actual} of ${expected} addresses"
	fi

	# A table defined twice in one ruleset is its last definition: the
	# first request of a definition replaces what is there, only the
	# later chunks of the same definition add to it.
	pft_set_rules alcatraz \
	    "table <foo> { 192.0.2.1 }" \
	    "table <foo> { 192.0.2.2 }" \
	    "pass in from <foo>"
	atf_check -s exit:0 -o match:"192.0.2.2" -o not-match:"192.0.2.1" \
	    jexec alcatraz pfctl -t foo -T show
}

define_large_cleanup()
{
	pft_cleanup
}

atf_test_case "test" "cleanup"
test_head()
{
	atf_set descr 'Test pfctl -T test functionality'
	atf_set require.user root
}

test_body()
{
	pft_init

	epair_send=$(vnet_mkepair)
	ifconfig ${epair_send}a 192.0.2.1/24 up

	vnet_mkjail alcatraz ${epair_send}b
	jexec alcatraz ifconfig ${epair_send}b 192.0.2.2/24 up
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> counters { 192.0.2.1 }" \
	    "pass all" \
	    "match in from <foo> to any" \
	    "match out from any to <foo>"

	atf_check -s exit:0 -o ignore ping -c 3 192.0.2.2

	atf_check -s exit:2 -e match:"0/1 addresses match." \
	    jexec alcatraz pfctl -t foo -T test 1.2.3.4
	atf_check -s exit:0 -e match:"1/1 addresses match." \
	    jexec alcatraz pfctl -t foo -T test 192.0.2.1
}

test_cleanup()
{
	pft_cleanup
}

atf_test_case "test_verbose" "cleanup"
test_verbose_head()
{
	atf_set descr 'Test pfctl -v -T test per-address feedback'
	atf_set require.user root
}

test_verbose_body()
{
	pft_init

	vnet_mkjail alcatraz
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> persist { 192.0.2.1 198.51.100.0/24 !198.51.100.7 }" \
	    "pass all"

	# -v lists only the matching addresses.
	atf_check -s exit:2 -e match:"2/4 addresses match." \
	    -o match:"^M  192\.0\.2\.1$" \
	    -o match:"^M  198\.51\.100\.5$" \
	    -o not-match:"198\.51\.100\.7" \
	    -o not-match:"1\.2\.3\.4" \
	    jexec alcatraz pfctl -t foo -v -T test \
	    192.0.2.1 198.51.100.5 198.51.100.7 1.2.3.4

	# -vv lists every address and the table entry it matched.
	atf_check -s exit:2 -e match:"2/4 addresses match." \
	    -o match:"^M  192\.0\.2\.1	 192\.0\.2\.1$" \
	    -o match:"^M  198\.51\.100\.5	 198\.51\.100\.0/24$" \
	    -o match:"^   198\.51\.100\.7	!198\.51\.100\.7$" \
	    -o match:"^   1\.2\.3\.4	 nomatch$" \
	    jexec alcatraz pfctl -t foo -vv -T test \
	    192.0.2.1 198.51.100.5 198.51.100.7 1.2.3.4

	# libpfctl tests 256 addresses per request, check across requests.
	for i in `seq 1 255`; do
		echo "203.0.113.${i}"
	done > addrs
	echo "1.2.3.4" >> addrs
	echo "198.51.100.5" >> addrs
	atf_check -s exit:2 -e match:"1/257 addresses match." \
	    -o match:"^   203\.0\.113\.255	 nomatch$" \
	    -o match:"^   1\.2\.3\.4	 nomatch$" \
	    -o match:"^M  198\.51\.100\.5	 198\.51\.100\.0/24$" \
	    jexec alcatraz pfctl -t foo -vv -T test -f $(pwd)/addrs
}

test_verbose_cleanup()
{
	pft_cleanup
}

atf_test_case "show_no_counters" "cleanup"
show_no_counters_head()
{
	atf_set descr 'Test pfctl -v -T show on a table without counters'
	atf_set require.user root
}

show_no_counters_body()
{
	pft_init

	vnet_mkjail alcatraz
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> persist { 192.0.2.1 }" \
	    "table <bar> persist counters { 192.0.2.1 }" \
	    "pass all"

	atf_check -s exit:0 -e ignore \
	    -o match:"Cleared:" -o not-match:"In/Block:" \
	    jexec alcatraz pfctl -t foo -v -T show
	atf_check -s exit:0 -e ignore \
	    -o match:"Cleared:" -o match:"In/Block:" \
	    jexec alcatraz pfctl -t bar -v -T show
}

show_no_counters_cleanup()
{
	pft_cleanup
}

atf_test_case "toggle_counters" "cleanup"
toggle_counters_head()
{
	atf_set descr 'Test handling of counters when updating a table entry'
	atf_set require.user root
}

toggle_counters_body()
{
	pft_init

	vnet_mkjail alcatraz
	jexec alcatraz pfctl -e

	pft_set_rules alcatraz \
	    "table <foo> persist counters { 192.0.2.1 }"
	pft_set_rules noflush alcatraz \
	    "table <foo> persist { !192.0.2.1 }"
	pft_set_rules noflush alcatraz \
	    "table <foo> persist { 192.0.2.1 }"
	pft_set_rules noflush alcatraz \
	    "table <foo> persist counters { 192.0.2.1 }"
	pft_set_rules noflush alcatraz \
	    "table <foo> persist counters { !192.0.2.1 }"
	pft_set_rules noflush alcatraz \
	    "table <foo> persist { 192.0.2.1 }"
}

toggle_counters_cleanup()
{
	pft_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case "v4_counters"
	atf_add_test_case "v6_counters"
	atf_add_test_case "match_counters"
	atf_add_test_case "zero_one"
	atf_add_test_case "zero_all"
	atf_add_test_case "zero_twice"
	atf_add_test_case "reset_nonzero"
	atf_add_test_case "pr251414"
	atf_add_test_case "automatic"
	atf_add_test_case "network"
	atf_add_test_case "pr259689"
	atf_add_test_case "precreate"
	atf_add_test_case "anchor"
	atf_add_test_case "anchor_slash"
	atf_add_test_case "flush"
	atf_add_test_case "large"
	atf_add_test_case "show_recursive"
	atf_add_test_case "in_anchor"
	atf_add_test_case "replace"
	atf_add_test_case "replace_verbose"
	atf_add_test_case "replace_create"
	atf_add_test_case "load"
	atf_add_test_case "define_large"
	atf_add_test_case "test"
	atf_add_test_case "test_verbose"
	atf_add_test_case "show_no_counters"
	atf_add_test_case "toggle_counters"
}

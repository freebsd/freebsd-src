#!/bin/sh

# Long sleep duration.  Needs to be longer than it takes for each test
# case to run, but not so long that it becomes a problem if we fail to
# clean it up.
long=10

# Short sleep duration.  Needs to be just long enough for background
# processes to react to our actions.  Smaller values may result in
# flakyness; larger values will cause the test to run slower.
short=0.1

atf_test_case pkill_j_jid cleanup
pkill_j_jid_head()
{
	atf_set descr "pkill -j <jid>"
	atf_set require.user "root"
}
pkill_j_jid_body()
{
	base=$(atf_get ident)
	sleep=${base}_sleep
	atf_check ln -sf /bin/sleep $sleep

	# Launch two jails, each running a copy of sleep
	jname1=${base}_1
	atf_check jail -c path=/ name=${jname1} \
	    command=daemon -p ${PWD}/pid1 ${PWD}/$sleep $long
	jname2=${base}_2
	atf_check jail -c path=/ name=${jname2} \
	    command=daemon -p ${PWD}/pid2 ${PWD}/$sleep $long

	# Launch an unjailed sleep
	atf_check daemon -p ${PWD}/pid3 ${PWD}/$sleep $long

	# Give the sleeps a moment to start
	sleep $short

	# Kill the jailed sleeps
	jid1=$(jls -j ${jname1} jid)
	jid2=$(jls -j ${jname2} jid)
	atf_check pkill -f -j ${jid1},${jid2} "$sleep $long"
	sleep $short

	# Check that the jailed sleeps are gone but the unjailed sleep
	# is still there
	atf_check ! test -f pid1
	atf_check ! test -f pid2
	atf_check test -f pid3

	# Kill the unjailed sleep
	atf_check pkill -F pid3
}
pkill_j_jid_cleanup()
{
	base=$(atf_get ident)
	jail -r ${base}_1 || true
	jail -r ${base}_2 || true
	[ -f pid1 ] && pkill -F pid1 || true
	[ -f pid2 ] && pkill -F pid2 || true
	[ -f pid3 ] && pkill -F pid3 || true
}

atf_test_case pkill_j_any cleanup
pkill_j_any_head()
{
	atf_set descr "pkill -j any"
	atf_set require.user "root"
}
pkill_j_any_body()
{
	base=$(atf_get ident)
	sleep=${base}_sleep
	atf_check ln -sf /bin/sleep $sleep

	# Launch two jails, each running a copy of sleep
	jname1=${base}_1
	atf_check jail -c path=/ name=${jname1} \
	    command=daemon -p ${PWD}/pid1 ${PWD}/$sleep $long
	jname2=${base}_2
	atf_check jail -c path=/ name=${jname2} \
	    command=daemon -p ${PWD}/pid2 ${PWD}/$sleep $long

	# Launch an unjailed sleep
	atf_check daemon -p ${PWD}/pid3 ${PWD}/$sleep $long

	# Give the sleeps a moment to start
	sleep $short

	# Kill the jailed sleeps
	atf_check pkill -f -j any "$sleep $long"
	sleep $short

	# Check that the jailed sleeps are gone but the unjailed sleep
	# is still there
	atf_check ! test -f pid1
	atf_check ! test -f pid2
	atf_check test -f pid3

	# Kill the unjailed sleep
	atf_check pkill -F pid3
}
pkill_j_any_cleanup()
{
	base=$(atf_get ident)
	jail -r ${base}_1 || true
	jail -r ${base}_2 || true
	[ -f pid1 ] && pkill -F pid1 || true
	[ -f pid2 ] && pkill -F pid2 || true
	[ -f pid3 ] && pkill -F pid3 || true
}

atf_test_case pkill_j_none cleanup
pkill_j_none_head()
{
	atf_set descr "pkill -j none"
	atf_set require.user "root"
}
pkill_j_none_body()
{
	base=$(atf_get ident)
	sleep=${base}_sleep
	atf_check ln -sf /bin/sleep $sleep

	# Launch a jailed sleep
	jname1=${base}_1
	atf_check jail -c path=/ name=${jname1} \
	    command=daemon -p ${PWD}/pid1 ${PWD}/$sleep $long

	# Launch an unjailed sleep
	atf_check daemon -p ${PWD}/pid2 ${PWD}/$sleep $long

	# Give the sleeps a moment to start
	sleep $short

	# Kill the unjailed sleep
	atf_check pkill -f -j none "$sleep $long"
	sleep $short

	# Check that the unjailed sleep is gone but the jailed sleep
	# is still there
	atf_check test -f pid1
	atf_check ! test -f pid2

	# Kill the jailed sleep
	atf_check pkill -F pid1
}
pkill_j_none_cleanup()
{
	base=$(atf_get ident)
	jail -r ${base}_1 || true
	[ -f pid1 ] && pkill -F pid1 || true
	[ -f pid2 ] && pkill -F pid2 || true
}


atf_test_case pkill_j_jname cleanup
pkill_j_jname_head()
{
	atf_set descr "pkill -j <jname>"
	atf_set require.user "root"
}
pkill_j_jname_body()
{
	base=$(atf_get ident)
	sleep=${base}_sleep
	atf_check ln -sf /bin/sleep $sleep

	# Launch two jails, each running a copy of sleep
	jname1=${base}_1
	atf_check jail -c path=/ name=${jname1} \
	    command=daemon -p ${PWD}/pid1 ${PWD}/$sleep $long
	jname2=${base}_2
	atf_check jail -c path=/ name=${jname2} \
	    command=daemon -p ${PWD}/pid2 ${PWD}/$sleep $long

	# Launch an unjailed sleep
	atf_check daemon -p ${PWD}/pid3 ${PWD}/$sleep $long

	# Give the sleeps a moment to start
	sleep $short

	# Kill the jailed sleeps
	atf_check pkill -f -j ${jname1},${jname2} "$sleep $long"
	sleep $short

	# Check that the jailed sleeps are gone but the unjailed sleep
	# is still there
	atf_check ! test -f pid1
	atf_check ! test -f pid2
	atf_check test -f pid3

	# Kill the unjailed sleep
	atf_check pkill -F pid3
}
pkill_j_jname_cleanup()
{
	base=$(atf_get ident)
	jail -r ${base}_1 || true
	jail -r ${base}_2 || true
	[ -f pid1 ] && pkill -F pid1 || true
	[ -f pid2 ] && pkill -F pid2 || true
	[ -f pid3 ] && pkill -F pid3 || true
}

atf_init_test_cases()
{
	atf_add_test_case pkill_j_jid
	atf_add_test_case pkill_j_any
	atf_add_test_case pkill_j_none
	atf_add_test_case pkill_j_jname
}

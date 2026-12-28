PACKAGE=	tests

TESTSDIR=       ${TESTSBASE}/sys/netpfil/ipfw

ATF_TESTS_C+=	nat44_config

ATF_TESTS_SH+=	fwd \
		divert \
		ipv6-flow-id \
		log \
		lookup \
		nat \
		setmss \
		skipto \
		table \
		tcpmss \
		uid \
		unmapped

ATF_TESTS_C+=	nat_getlog \
		rule_check

${PACKAGE}FILES+=	fwd_inetd.conf \
			lookup_inetd.conf \
			uid_inetd.conf

# Allow tests to run in parallel in their own jails
TEST_METADATA+= execenv="jail"
TEST_METADATA+= execenv_jail_params="vnet allow.raw_sockets"

.include <bsd.test.mk>

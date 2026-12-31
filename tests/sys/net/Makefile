PACKAGE=	tests

TESTSDIR=	${TESTSBASE}/sys/net
BINDIR=		${TESTSDIR}

ATF_TESTS_C+=	if_epair
ATF_TESTS_C+=	toeplitz_test
ATF_TESTS_SH+=	if_epair_test
ATF_TESTS_SH+=	if_bridge_test
ATF_TESTS_SH+=	if_clone_test
ATF_TESTS_SH+=	if_gif
ATF_TESTS_SH+=	if_gre
ATF_TESTS_SH+=	if_lagg_test
ATF_TESTS_SH+=	if_stf
ATF_TESTS_SH+=	if_tun_test
ATF_TESTS_SH+=	if_vlan
ATF_TESTS_SH+=	if_wg
ATF_TESTS_SH+=	if_geneve
TEST_METADATA+=	execenv="jail"
TEST_METADATA+=	execenv_jail_params="vnet allow.raw_sockets"

TESTS_SUBDIRS+=	bpf
TESTS_SUBDIRS+=	if_ovpn
TESTS_SUBDIRS+=	wg
TESTS_SUBDIRS+=	routing

# The netmap bridge application is used by if_bridge and if_wg tests.
.PATH:	${SRCTOP}/tools/tools/netmap
PROGS+=		bridge
LIBADD.bridge+=	netmap

${PACKAGE}FILES+=	\
		dhclient_pcp.conf \
		pcp.py \
		stp.py

${PACKAGE}FILESMODE_pcp.py=		0555
${PACKAGE}FILESMODE_stp.py=		0555

MAN=
PROGS+=		bpf_write
PROGS+=		randsleep
PROGS+=		transient_tuntap

# toeplitz_test runs the kernel's toeplitz_hash().
.PATH:	${SRCTOP}/sys/net
SRCS.toeplitz_test=	toeplitz_test.c toeplitz.c

CFLAGS+=        -I${.CURDIR:H:H}

.include <bsd.test.mk>

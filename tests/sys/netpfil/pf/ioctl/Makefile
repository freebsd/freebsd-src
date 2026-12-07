PACKAGE=	tests

TESTSDIR=       ${TESTSBASE}/sys/netpfil/pf/ioctl

# Allow tests to run in parallel in their own jails
TEST_METADATA+= execenv="jail"
TEST_METADATA+= execenv_jail_params="vnet"

CFLAGS+=	-I${SRCTOP}/lib/libpfctl -I${OBJTOP}/lib/libpfctl
LIBADD+=	pfctl

ATF_TESTS_C += \
	validation

.include <bsd.test.mk>

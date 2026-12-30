.include <src.opts.mk>

PACKAGE=	tests

TESTSDIR=	${TESTSBASE}/lib/libcmb

PLAIN_TESTS_C=	test1 test2 test3 test4 test5 test6

CFLAGS+=	-I${.CURDIR:H}
LIBADD+=	cmb

.if ${MK_OPENSSL} != "no"
LIBADD+=	crypto
.endif

.include <bsd.test.mk>

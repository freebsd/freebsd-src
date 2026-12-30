.include <src.opts.mk>

PACKAGE=	cmb
PROG=		cmb
MAN=		cmb.1

CFLAGS+=	-I${SRCTOP}/lib/libcmb
LIBADD+=	cmb

.if ${MK_OPENSSL} != "no"
CFLAGS+=	-DHAVE_LIBCRYPTO
LIBADD+=	crypto
.endif

.include <bsd.prog.mk>

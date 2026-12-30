.include <src.opts.mk>

PACKAGE=	cmb
LIB=		cmb
SHLIB_MAJOR=	0
INCS=		cmb.h
MAN=		cmb.3
MLINKS+=	cmb.3 cmb_add.3 \
		cmb.3 cmb_add_find.3 \
		cmb.3 cmb_count.3 \
		cmb.3 cmb_div.3 \
		cmb.3 cmb_div_find.3 \
		cmb.3 cmb_mul.3 \
		cmb.3 cmb_mul_find.3 \
		cmb.3 cmb_parse.3 \
		cmb.3 cmb_parse_file.3 \
		cmb.3 cmb_print.3 \
		cmb.3 cmb_sub.3 \
		cmb.3 cmb_sub_find.3 \
		cmb.3 cmb_version.3
.if ${MK_OPENSSL} != "no"
MLINKS+=	cmb.3 cmb_add_bn.3 \
		cmb.3 cmb_add_find_bn.3 \
		cmb.3 cmb_bn.3 \
		cmb.3 cmb_count_bn.3 \
		cmb.3 cmb_div_bn.3 \
		cmb.3 cmb_div_find_bn.3 \
		cmb.3 cmb_mul_bn.3 \
		cmb.3 cmb_mul_find_bn.3 \
		cmb.3 cmb_print_bn.3 \
		cmb.3 cmb_sub_bn.3 \
		cmb.3 cmb_sub_find_bn.3
.endif
SRCS=		cmb.c

CFLAGS+=	-I${.CURDIR}

.if !empty(CMB_DEBUG) && ${CMB_DEBUG} != 0 && ${CMB_DEBUG} != "false"
CFLAGS+=	-DCMB_DEBUG=1
LIBADD+=	termcapw
.elif !empty(CFLAGS:M-DCMB_DEBUG*:N-DCMB_DEBUG=0:N-DCMB_DEBUG=false) || \
    !empty(CFLAGS.cmb.c:M-DCMB_DEBUG*:N-DCMB_DEBUG=0:N-DCMB_DEBUG=false)
LIBADD+=	termcapw
.endif

.if ${MK_OPENSSL} != "no"
CFLAGS+=	-DHAVE_LIBCRYPTO
INCS+=		cmb_bn.h
LIBADD+=	crypto
.else
INCS+=		cmb_bn_stub.h
INCSNAME_cmb_bn_stub.h=	cmb_bn.h
.endif

HAS_TESTS=
SUBDIR.${MK_TESTS}+=	tests

.include <bsd.lib.mk>

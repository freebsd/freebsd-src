CXGBE = ${SRCTOP}/sys/dev/cxgbe
.PATH: ${CXGBE}/cxgbei

KMOD=	cxgbei

SRCS=	cxgbei.c
SRCS+=	icl_cxgbei.c
SRCS+=	bus_if.h
SRCS+=	device_if.h
SRCS+=	opt_inet.h
SRCS+=	opt_inet6.h
SRCS+=	opt_kern_tls.h
SRCS+=	pci_if.h
SRCS+=	opt_cam.h
SRCS+=	icl_conn_if.h

CFLAGS+= -I${CXGBE}

.include <bsd.kmod.mk>

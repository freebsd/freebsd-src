CXGBE=	${SRCTOP}/sys/dev/cxgbe
.PATH: ${CXGBE}/crypto

KMOD=	ccr

SRCS=	t4_crypto.c
SRCS+=	bus_if.h
SRCS+=	device_if.h
SRCS+=	cryptodev_if.h
SRCS+=	pci_if.h

CFLAGS+= -I${CXGBE}

.include <bsd.kmod.mk>

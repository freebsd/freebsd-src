.PATH: ${SRCTOP}/sys/crypto/ccp

KMOD=	ccp

SRCS=	ccp.c ccp_hardware.c ccp_lsb.c
SRCS+=	ccp.h ccp_hardware.h ccp_lsb.h
SRCS+=	opt_ddb.h
SRCS+=	bus_if.h
SRCS+=	device_if.h
SRCS+=	cryptodev_if.h
SRCS+=	pci_if.h

.include <bsd.kmod.mk>

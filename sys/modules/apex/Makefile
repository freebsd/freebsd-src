.PATH: ${SRCTOP}/sys/dev/apex ${SRCTOP}/sys/dev/gasket

KMOD=	apex
SRCS=	apex.c
SRCS+=	gasket_if.h
SRCS+=	device_if.h bus_if.h pci_if.h

.include <bsd.kmod.mk>

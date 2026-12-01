.PATH: ${SRCTOP}/sys/dev/mem
.PATH: ${SRCTOP}/sys/${MACHINE}/${MACHINE}
.PATH: ${SRCTOP}/sys/${MACHINE_CPUARCH}/${MACHINE_CPUARCH}
.if ${MACHINE_CPUARCH} == "amd64"
.PATH: ${SRCTOP}/sys/x86/x86
.endif

KMOD=	mem
SRCS=	mem.c memdev.c memutil.c
.if ${MACHINE_CPUARCH} == "amd64"
SRCS+=	x86_mem.c
.endif
SRCS+=	bus_if.h device_if.h

.include <bsd.kmod.mk>

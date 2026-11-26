.PATH: ${SRCTOP}/sys/dev/sound/pci/acp

KMOD=	snd_acp
SRCS=	device_if.h bus_if.h pci_if.h acpi_if.h opt_acpi.h
SRCS+=	channel_if.h mixer_if.h
SRCS+=	acp.c acp-pdm.c

.include <bsd.kmod.mk>

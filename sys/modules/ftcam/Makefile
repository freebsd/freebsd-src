.PATH: ${SRCTOP}/sys/dev/ftcam

KMOD=	ftcam
SRCS=	ftcam.c ftcam_hw.c ftcam_isp.c \
	acpi_if.h bus_if.h device_if.h pci_if.h video_if.h vnode_if.h \
	opt_acpi.h

.include <bsd.kmod.mk>
